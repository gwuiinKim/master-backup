echo "inserting module.."
sudo insmod /home/gwuiinkim/vectordb/nvmevirt/nvmev.ko memmap_start=32G memmap_size=32G cpus=7,8   
echo "module inserted."


# sudo dd if=/dev/zero of=/dev/nvme1n1 bs=1M count=1


echo "setup SPDK.."
sudo /home/gwuiinkim/vectordb/spdk/scripts/setup.sh
echo "finished."


