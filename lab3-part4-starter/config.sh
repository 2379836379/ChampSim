export CHAMPSIM_ROOT=/champsim
export PART4_ROOT=/champsim/lab3-part4-starter
export PIN_ROOT=/pin-external-4.3-99850-gce5652921-gcc-linux

make -C tracer PIN_ROOT="$PIN_ROOT"
cd "$CHAMPSIM_ROOT"
./config.sh --no-compile-all-modules "$PART4_ROOT/part4_config.json"
make -j8
cd "$PART4_ROOT"