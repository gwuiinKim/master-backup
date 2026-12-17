echo "inserting module.."
sudo insmod /home/gwuiinkim/nif/nvmevirt/nvmev.ko memmap_start=32G memmap_size=32G cpus=7,8   
echo "module inserted."


echo "setup SPDK.."
sudo /home/gwuiinkim/nif/spdk/scripts/setup.sh
echo "finished."

