# Wandelt eine Datei in ein C-Array um (ohne Python-Abhaengigkeit).
# Aufruf: cmake -DIN=<datei> -DOUT=<datei.c> -DVAR=<name> -DVERSION=<x.y.z> -P embed_file.cmake
file(READ "${IN}" content)
string(REPLACE "__VERSION__" "${VERSION}" content "${content}")
set(tmp "${OUT}.tmp")
file(WRITE "${tmp}" "${content}")
file(READ "${tmp}" hex HEX)
file(REMOVE "${tmp}")
string(LENGTH "${hex}" hexlen)
math(EXPR len "${hexlen} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," arr "${hex}")
string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n" arr "${arr}")
file(WRITE "${OUT}" "/* automatisch erzeugt aus ${IN} - nicht bearbeiten */\n#include <stdint.h>\nconst uint8_t ${VAR}[] = {\n${arr}\n};\nconst uint32_t ${VAR}_len = ${len};\n")
