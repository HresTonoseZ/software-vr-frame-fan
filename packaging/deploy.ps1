<#
.SYNOPSIS
  Installs, updates, rolls back or removes the app on the Steam Frame over SSH
  (used by Install.bat / Uninstall.bat). The same file in FrameAwake, FrameFan, FrameFX
  and FrameHands except for the three lines after param().

.DESCRIPTION
  Install: takes the newest release package (checked against its .sha256), or
  dist\ when GitHub cannot be reached, streams it to the headset over ONE ssh
  connection (so a password is asked at most once), unpacks it in /tmp, runs
  install.sh and deletes the temporary files.
  -FromSource: sends this source folder instead, builds it on the headset in a
  temporary folder (~/.cache/<app>-build.*), installs the result and deletes the
  sources and the build, also when the build fails.
  -Rollback: goes back to the version before the last update.
  -Uninstall: removes the app and everything it created.
  -Probe: read-only diagnostics (when the app has packaging\probe.sh).
  An app with a part that runs as root (FrameFan's fan service, root/install-root.sh)
  installs or removes it with sudo afterwards, in a terminal so sudo can ask the password.

.EXAMPLE
  .\packaging\deploy.ps1                         # asks for the headset address
  .\packaging\deploy.ps1 -FrameHost 192.168.1.50
  .\packaging\deploy.ps1 -FromSource             # build this checkout on the headset
  .\packaging\deploy.ps1 -Rollback
  .\packaging\deploy.ps1 -Uninstall
#>
param(
  [string]$FrameHost = '',
  [string]$User = 'steamos',
  [string]$Package = '',
  [switch]$FromSource,
  [switch]$Rollback,
  [switch]$Uninstall,
  [switch]$Probe
)
$App = 'framefan'
$Name = 'FrameFan'
$Repo = 'HresTonoseZ/software-vr-frame-fan'

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$asset = "$App-aarch64.tar.gz"

if (-not (Get-Command ssh -ErrorAction SilentlyContinue)) {
  throw "ssh is not available. Enable 'OpenSSH Client' in Windows Settings > Optional features."
}
if (-not $FrameHost) {
  $answer = Read-Host "Headset address [frame.local]"
  $FrameHost = if ($answer) { $answer.Trim() } else { 'frame.local' }
}
$target = "$User@$FrameHost"

# Runs ssh with an optional file as its stdin. The file is attached with cmd's
# `<` redirection: Windows OpenSSH corrupts binary data written to a stdin pipe.
# `$Command` must not contain double quotes.
function Invoke-Remote([string]$Command, [string]$StdinFile = '', [switch]$Tty) {
  $t = if ($Tty) { '-t ' } else { '' }
  $ssh = "ssh $t-o ConnectTimeout=15 $target `"$Command`""
  if ($StdinFile) { $ssh += " < `"$StdinFile`"" }
  $psi = New-Object System.Diagnostics.ProcessStartInfo 'cmd.exe', "/d /s /c `"$ssh`""
  $psi.UseShellExecute = $false
  $p = [System.Diagnostics.Process]::Start($psi)
  $p.WaitForExit()
  return $p.ExitCode
}

# Newest release package, checked against its .sha256; else a local build in dist\.
function Get-Package {
  $dist = Join-Path $root 'dist'
  $out = Join-Path $dist $asset
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  # The newest release's tag, from where releases/latest redirects, so the package and its
  # .sha256 both come from that one release (".../latest/download/..." can still answer 404
  # for a minute after a release is published, or switch releases between the two files).
  $tag = ''
  try {
    $req = [System.Net.HttpWebRequest]::Create("https://github.com/$Repo/releases/latest")
    $req.AllowAutoRedirect = $false
    $req.UserAgent = 'deploy.ps1'
    $resp = $req.GetResponse()
    $loc = $resp.Headers['Location']
    $resp.Close()
    if ($loc -match '/releases/tag/([^/?#]+)$') { $tag = $Matches[1] }
  } catch { }
  if ($tag) { $url = "https://github.com/$Repo/releases/download/$tag/$asset" }
  else { $url = "https://github.com/$Repo/releases/latest/download/$asset" }
  Write-Host "Downloading the newest release $tag..."
  try {
    New-Item -ItemType Directory -Force $dist | Out-Null
    for ($try = 1; $true; $try++) {
      try { Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile "$out.tmp"; break }
      catch {
        if ($try -ge 3) { throw }
        Write-Host "  The download failed ($($_.Exception.Message)); trying again in 10 s..."
        Start-Sleep -Seconds 10
      }
    }
    $sum = (Invoke-WebRequest -UseBasicParsing -Uri "$url.sha256").Content
    if ($sum -is [byte[]]) { $sum = [Text.Encoding]::ASCII.GetString($sum) }
    $expected = ($sum -split '\s+')[0].ToLower()
    $actual = (Get-FileHash -Algorithm SHA256 "$out.tmp").Hash.ToLower()
    if ($expected -ne $actual) { throw "the download is damaged (checksum mismatch)" }
    Move-Item -Force "$out.tmp" $out
    return $out
  } catch {
    Write-Host "Could not get the release ($($_.Exception.Message)); using the local package if there is one."
  }
  Remove-Item "$out.tmp" -ErrorAction SilentlyContinue
  if (Test-Path $out) {
    # Said loudly: an older package left in dist\ must not pass for the newest release.
    $v = '?'
    try { $v = (& "$env:SystemRoot\System32\tar.exe" -xzOf $out "$App/VERSION" 2>$null | Select-Object -First 1) } catch { }
    Write-Warning "Installing the package already in dist\ (version $v), NOT the newest release."
    return $out
  }
  throw "No package found. Build one (see README) or put $asset into dist\."
}

# The installed copy of install.sh: in app\ since the app/ layout, before that
# next to the program.
$installed = "d=~/.local/share/$App; f=`$d/app/install.sh; [ -f `$f ] || f=`$d/install.sh; " +
             "if [ ! -f `$f ]; then echo $Name is not installed.; exit 1; fi; "

if ($Probe) {
  $script = Join-Path $PSScriptRoot 'probe.sh'
  if (-not (Test-Path $script)) { throw "$Name has no diagnostics script." }
  Write-Host "Running read-only diagnostics on $target ..."
  exit (Invoke-Remote 'bash -s' $script)
}

# The part that runs as root, if the app has one (FrameFan's fan service: root/install-root.sh in the
# sources Install.bat runs from). It is installed or updated with sudo when it is missing or not the one in the
# installed package; one more ssh connection, in a terminal so that sudo can ask the headset password.
# Apps without one make no extra connection.
$hasRoot = Test-Path (Join-Path $root 'root/install-root.sh')
function Install-RootPart {
  if (-not $hasRoot) { return 0 }
  $d = "~/.local/share/$App/app"
  Write-Host ""
  Write-Host "$Name's root part: if it is missing or older, sudo asks the headset password (the one set in Developer Mode)."
  Write-Host "Never set one? On the headset, open Konsole and run passwd, then run this again."
  $rc = Invoke-Remote ("[ -f $d/root/install-root.sh ] || exit 0; " +
                       "if $d/$App install-service 2>/dev/null | grep -q 'current.:true'; then echo The root part is up to date.; exit 0; fi; " +
                       "sudo bash $d/root/install-root.sh") -Tty
  if ($rc -ne 0) { Write-Host "The root part was not installed; $Name tells you in its window how to do it later." }
  return $rc
}

if ($Uninstall) {
  Write-Host "Removing $Name from $target ..."
  $rc = Invoke-Remote ($installed + 'bash $f --uninstall')
  if ($rc -eq 0 -and $hasRoot) {
    Write-Host "Removing $Name's root part (sudo: the headset password; Ctrl+C lets it remove itself within a minute) ..."
    Invoke-Remote "[ -e /etc/$App/uninstall-root.sh ] || exit 0; sudo bash /etc/$App/uninstall-root.sh" -Tty | Out-Null
  }
  exit $rc
}

if ($Rollback) {
  Write-Host "Going back to the previous version of $Name on $target ..."
  exit (Invoke-Remote ($installed + 'bash $f --rollback'))
}

if ($FromSource) {
  # Sources go to a temporary folder on the headset (disk, not RAM); the trap
  # deletes it when the build or the install ends or fails.
  $sha = ''  # commit shown in About; empty for a source zip without git
  try { $sha = (& git -C $root rev-parse HEAD 2>&1 | Select-Object -First 1) } catch { }
  if ($sha -notmatch '^[0-9a-f]{40}$') { $sha = '' }
  $tmp = Join-Path ([IO.Path]::GetTempPath()) "$App-src-$PID.tar.gz"
  & "$env:SystemRoot\System32\tar.exe" --exclude=build --exclude=dist --exclude=.git -czf $tmp -C $root .
  if ($LASTEXITCODE -ne 0) { throw "Could not pack the sources" }
  try {
    Write-Host "Building $Name from source on $target (a few minutes) ..."
    $cmd = "set -e; mkdir -p ~/.cache; rm -rf ~/.cache/$App-build.*; " +
           "b=`$(mktemp -d ~/.cache/$App-build.XXXXXX); trap 'rm -rf `$b' EXIT; " +
           'mkdir $b/src; tar -xzf - -C $b/src; cd $b/src; ' +
           "GITHUB_REPOSITORY=$Repo GITHUB_SHA=$sha BUILD_DIR=`$b/build OUT_DIR=`$b/out bash packaging/package.sh; " +
           "bash `$b/build/pkg/$App/install.sh"
    $rc = Invoke-Remote $cmd $tmp
  } finally {
    Remove-Item $tmp -ErrorAction SilentlyContinue
  }
  if ($rc -eq 0) { Install-RootPart | Out-Null }
  exit $rc
}

if (-not $Package) { $Package = Get-Package }
Write-Host "Installing $(Split-Path -Leaf $Package) on $target ..."
# Unpacked straight from stdin into /tmp (RAM) and deleted afterwards.
$cmd = "rm -rf /tmp/$App-pkg && mkdir -p /tmp/$App-pkg && tar -xzf - -C /tmp/$App-pkg && " +
       "bash /tmp/$App-pkg/$App/install.sh; rc=`$?; rm -rf /tmp/$App-pkg; exit `$rc"
$rc = Invoke-Remote $cmd $Package
if ($rc -eq 0) { Install-RootPart | Out-Null }
exit $rc
