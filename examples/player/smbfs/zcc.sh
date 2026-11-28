#!/bin/sh
exec zig cc -target arm-linux-gnueabihf.2.20 "$@"
