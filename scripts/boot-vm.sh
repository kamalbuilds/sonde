#!/bin/bash
# Boot the image natively under qemu: serial on tcp :5580, sonded forwarded on host :7800.
export PATH=/opt/homebrew/bin:$PATH
cd "${WORK:-$HOME/mcp-vm}"
pkill -f 'qemu-system-x86_64.*mcp-vm' 2>/dev/null; sleep 1
exec qemu-system-x86_64 -name mcp-vm -smp 2 -cpu max -m 1G \
  -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 -kernel output/ifs.bin \
  -netdev user,id=net0,hostfwd=tcp::7800-:7800 -device virtio-net-pci,netdev=net0 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -display none -monitor none -serial tcp:0.0.0.0:5580,server,nowait -pidfile output/qemu.pid
