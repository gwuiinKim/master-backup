cc myapp.c -Iinclude -L. -lmyspdk -Wl,-rpath,'$ORIGIN' -o myapp
