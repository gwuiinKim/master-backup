echo "inserting module.."
sudo insmod ./nvmevirt/nvmev.ko memmap_start=32G memmap_size=32G cpus=7,8   
echo "module inserted."


mkdir -p /mnt/gikim

echo "making filesystem.."
sudo mkfs -t ext4 /dev/nvme1n1
sleep 1

echo "mounting filesystem.."
sudo mount -t ext4 /dev/nvme1n1 /mnt/gikim
sudo chown gwuiinkim:gwuiinkim /mnt/gikim
echo "finished."

echo "copying dataset.."
cp -r /home/gwuiinkim/vectordb/SPTAG/datasets/ /mnt/gikim/
echo "done."

