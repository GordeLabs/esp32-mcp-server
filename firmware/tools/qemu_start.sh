#!/bin/bash
# Builds the QEMU variant (ESP32 + emulated Ethernet instead of Wi-Fi) and boots it
# in the background with Docker. The board's web server is then at http://127.0.0.1:8080.
# Set DOCKER="sudo docker" if your user cannot reach the Docker daemon.
set -e
cd "$(dirname "$0")/../.."
D=${DOCKER:-docker}
$D rm -f esp32-mcp-qemu >/dev/null 2>&1 || true
$D run -d --name esp32-mcp-qemu --network host -v "$PWD":/project -e HOME=/tmp -u "$(id -u):$(id -g)" \
  -w /project/firmware espressif/idf:v5.4.2 bash -c '
  . /opt/esp/idf/export.sh >/dev/null 2>&1
  idf.py -B build-qemu -DSDKCONFIG=build-qemu/sdkconfig -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.qemu" \
    build qemu --qemu-extra-args="-nic user,model=open_eth,hostfwd=tcp:127.0.0.1:8080-:80" 2>&1' >/dev/null
for i in $(seq 1 180); do
  if curl -sf -m 3 --noproxy '*' http://127.0.0.1:8080/api/state >/dev/null; then echo "board is up"; exit 0; fi
  sleep 5
done
$D logs esp32-mcp-qemu 2>&1 | tail -60
exit 1
