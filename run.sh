#!/bin/sh

mkdir -p build/bin
mkdir -p build/include
mkdir -p build/lib
cp include/* build/include
for library in lib/*; do
	cd $library
	cc -static -Wall -Wextra -I ../../include -g -c *.c || exit
	cd - >/dev/null
	ar -rc build/lib/$(basename $library).a $library/*.o || exit
done
for program in bin/*; do
	[ $program = "bin/util.h" ] && continue
	if [ -d $program ]; then
		cc -static -Wall -Wextra -I include -g -o build/bin/$(basename $program) $program/*.c build/lib/libc.a || exit
	else
		cc -static -Wall -Wextra -I include -g -o build/bin/$(basename $program .c) $program build/lib/libc.a || exit
	fi
done

sudo chroot build /bin/sh
