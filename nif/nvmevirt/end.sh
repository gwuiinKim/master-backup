echo "unmounting filesystem.."
sudo umount /dev/nvme1n1

sleep 1

echo "removing module.."
sudo rmmod nvmev
