#!/usr/bin/env bash
# Removes FrameFan completely: the same as `install.sh --uninstall`, kept under
# this name in both apps. Add --keep-settings to keep user/.
exec bash "$(dirname "${BASH_SOURCE[0]}")/install.sh" --uninstall "$@"
