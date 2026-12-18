#!/bin/sh
# sign.sh IDENTITY BUNDLE [KEYCHAIN PASSWORD_FILE]: sign the app bundle. With a keychain of its own (on the user's
# keychain search list), unlock it first: builds over ssh cannot use the login keychain, which stays locked there.
set -e
if [ -n "$3" ]; then
  security unlock-keychain -p "$(cat "$4")" "$3"
  exec codesign --force --keychain "$3" --sign "$1" "$2"
fi
exec codesign --force --sign "$1" "$2"
