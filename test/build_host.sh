#!/bin/sh
# Baut die PC-Simulation (Broker + Webserver mit POSIX-Sockets) nach test/build/host_sim
set -e
cd "$(dirname "$0")/.."
mkdir -p test/build
cmake -DIN=src/web/index.html -DOUT=test/build/web_index.c -DVAR=web_index_html -DVERSION=host-test -P cmake/embed_file.cmake
cc -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined \
   -Isrc -o test/build/host_sim \
   test/host_main.c test/net_io_posix.c test/build/web_index.c \
   src/out.c src/settings.c src/monitor.c src/mqtt_broker.c src/http_server.c
echo "OK: test/build/host_sim"
