{
  runCommand,
  autoPatchelfHook,
  stdenv,
  deps,
}:
runCommand "clice-test-toolchain"
  {
    nativeBuildInputs = [ autoPatchelfHook ];
    buildInputs = [ stdenv.cc.libc ];
    dontFixup = true;
  }
  ''
    tar xf ${deps} --wildcards 'external/xclang++xclang+xclang_*-unknown-linux-gnu/*'
    mv external/xclang++xclang+xclang_*-unknown-linux-gnu "$out"
    chmod -R u+w "$out"
    autoPatchelf "$out/bin"
  ''
