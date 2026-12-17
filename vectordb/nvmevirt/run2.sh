# sudo cgcreate -a $USER:$USER -t $USER:$USER -g memory:llama
# sudo cgset -r memory.limit_in_bytes=4294967296 llama
sudo cgexec -g memory:llama ~/newbie/llama.cpp/build/bin/llama-cli --no-warmup -m /nvme/llama3-8b-Q8_0.gguf -p "hello world" -n 32

