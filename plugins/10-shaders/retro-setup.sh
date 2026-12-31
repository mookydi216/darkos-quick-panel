#!/bin/bash
# Dave's Retro Shaders makes its shader files the first time its own menu opens. This runs only that part of it, so
# the Shaders page can offer them. $1 = the tool's script
F="$1"; [ -f "$F" ] || exit 1
[ "$(id -u)" = 0 ] || exec sudo -n bash "$0" "$@"
CURR_TTY=/dev/null; SHADERPATH=/home/ark/.config/retroarch/shaders
FLAG=$(sed -n 's/^FLAG="\(.*\)"/\1/p' "$F" | head -1); [ -n "$FLAG" ] || exit 1
W=640; H=480 # this family of consoles has a 4:3 screen
dialog() { :; }
# from "delete_files" up to the next chapter of the tool; the shader code inside has closing brackets of its own
eval "$(sed -n '/^delete_files() {/,/^# Gamepad Setup/p' "$F")" || exit 1
mkdir -p "$SHADERPATH" /home/ark/.config/retroarch/overlay
create_files; r=$?
[ -f "$FLAG" ] && [ $r = 0 ]
