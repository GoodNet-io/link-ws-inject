{ stdenv
, cmake
, ninja
, pkg-config
, goodnet-core
, lib
}:

stdenv.mkDerivation {
  pname   = "goodnet-link-ws-inject";
  version = "0.1.0";
  src     = ./.;
  nativeBuildInputs = [ cmake ninja pkg-config ];
  buildInputs       = [ goodnet-core ];
  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DBUILD_TESTING=OFF"
  ];
  doCheck = false;

  meta = {
    description = "GoodNet plugin: WebSocket device bridge (ws-inject)";
    license     = lib.licenses.asl20; # Apache-2.0
    platforms   = lib.platforms.linux;
  };
}
