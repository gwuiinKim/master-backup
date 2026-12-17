echo "inserting module.."
sudo insmod ./nvmev.ko memmap_start=10G memmap_size=10G cpus=7,8   
echo "module inserted."

sleep 1
mkdir -p /nvme

echo "making filesystem.."
sudo mkfs -t ext4 /dev/nvme1n1
sleep 1

echo "mounting filesystem.."
mount -t ext4 /dev/nvme1n1 /nvme
echo "finished."

