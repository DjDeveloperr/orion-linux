#!/bin/bash

if [ $# == 0 ]; then
  echo "Using flatpak-debug build location"
  LOCATION=../build/flatpak-debug/oriongtk.flatpak
else
  echo "Using $1 as file to install from"
  LOCATION="$1"
fi

echo

# --reinstall replaces the app but keeps its data (profile, bookmarks, passwords). To start from a clean
# profile, run this first, on purpose: flatpak --user uninstall --delete-data com.doublone.Orion
if ! flatpak -y --noninteractive --user install --reinstall "$LOCATION"; then
  echo "Install failed, not starting Orion" >&2
  exit 1
fi
echo
flatpak --user run com.doublone.Orion
