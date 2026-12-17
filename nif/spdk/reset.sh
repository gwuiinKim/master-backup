sudo scripts/setup.sh reset 
sudo scripts/setup.sh 
sudo build/examples/hello_world
dd if=/dev/zero of=/dev/nvme1n1 bs=1M count=1
