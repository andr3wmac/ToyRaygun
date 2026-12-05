#!/bin/sh
cd "$(dirname "$0")" || exit 1
exec ./bin/premake5_osx xcode4
