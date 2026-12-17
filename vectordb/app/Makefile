CC := gcc
CFLAGS := -O2 -Wall -fPIC -fopenmp
INCDIR := /home/gwuiinkim/vectordb/spdklib
LIBDIR := /home/gwuiinkim/vectordb
LDFLAGS := -L$(LIBDIR) -Wl,-rpath,'$$ORIGIN' -fopenmp
LIBS := -lmyspdk

APP := myapp
SRCS := myapp.c

.PHONY: all clean

all: $(APP)

$(APP): $(SRCS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(INCDIR) -o $@ $^ $(LDFLAGS) $(LIBS)

clean:
	-rm -f $(APP)

