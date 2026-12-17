echo "inserting module.."
sudo insmod ./nvmev.ko memmap_start=32G memmap_size=32G cpus=7,8   
echo "module inserted."

# umount /dev/nvme1n1
# sudo dd if=/dev/zero of=/dev/nvme1n1 bs=1M count=1

# sleep 1
mkdir -p /mnt/gikim

echo "making filesystem.."
sudo mkfs -t ext4 /dev/nvme1n1
sleep 1

echo "mounting filesystem.."
sudo mount -t ext4 /dev/nvme1n1 /mnt/gikim
echo "finished."

echo "copying dataset.."
sudo cp -r /home/gwuiinkim/vectordb/SPTAG/datasets /mnt/gikim/


