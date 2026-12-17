# Mono LTVIR Rack

The optional rack uses the static player from Trinity Labs Engineering's
[LTVIR](https://github.com/Trinity-Labs-Engineering/ltvir). The tested source
revision is `0b6bbb5a0913d4244d68efd228eb8c42fed8ba0d` (player 0.6.0).
Install the development packages for libsndfile, FFTW3 and json-c in addition
to the usual Guitarix dependencies. From the Guitarix repository, set LTVIR
to that checkout and run the following commands.

```sh
prefix="$HOME/ltvir"
cmake -S "$LTVIR/player" -B "$LTVIR/build/player" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_TESTING=OFF
cmake --build "$LTVIR/build/player" -j2
cmake --install "$LTVIR/build/player"
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
cd trunk
./waf configure --ltvir --prefix=/usr --includeresampler --includeconvolver \
  --no-desktop-update --no-faust --no-ldconfig --no-lv2
./waf build --targets=guitarix -j2
```

The player runs direct FIR convolution with the current JACK quantum. Each
server has one mono module. Set `ltvir.prepare` to an absolute bank directory
to validate and allocate one pending player without touching active audio.
Clear the preparation string before preparing the same path again. Assign
`ltvir.bank` and enable `ltvir.on_off` to activate it. Changing to a different
bank falls back to loading on the control side. The audio callback takes no
locks and performs no file reads.

Poll `ltvir.loaded` and `ltvir.load_error` after activation, allowing at least
100 ms for the display refresh. Read `ltvir.sample_rate`, `ltvir.channels`,
`ltvir.snapshots`, `ltvir.taps` and `ltvir.captured_hz` for model properties.
Invalid banks pass dry audio and log the player error. Rate is a multiplier
from 0 to 4 and mix is a wet fraction from 0 to 1. Freeze holds the selected
`ltvir.phase_position` (0 to 1 cycle), including on bank or scene recall.
Position changes only affect playback while frozen. Unfreezing resumes
at the stored rate.
The JSON-RPC tap input uses beats per cycle. Reset and tap are rising edges.

To check block independence with a mono 48 kHz input and bank, set BANK and
INPUT and run this from trunk.

```sh
dir=$(mktemp -d)
for n in 32 64 128; do
  build/src/gx_head/guitarix --ltvir-render "$BANK" "$INPUT" "$dir/$n.wav" direct "$n" 0
done
cmp "$dir/32.wav" "$dir/64.wav" && cmp "$dir/32.wav" "$dir/128.wav"
```
