obj-m := gunyah_qcom_fix.o
gunyah_qcom_fix-y := src/qcom_fix_main.o

KDIR ?= /lib/modules/$(shell uname -r)/build
MDIR := $(realpath $(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ODIR := $(MDIR)/out/$(if $(VER),$(VER),android14-6.1)

ccflags-y += -std=gnu11 -Wall -Wextra -Wno-unused-parameter

.PHONY: all clean

all:
	@mkdir -p $(ODIR)/src
	make -C $(KDIR) M=$(ODIR) src=$(MDIR) srcroot=$(MDIR) modules

clean:
	make -C $(KDIR) M=$(ODIR) src=$(MDIR) srcroot=$(MDIR) clean
	rm -rf $(ODIR)

$(obj)/%.o: $(src)/%.c $(recordmcount_source) FORCE
	$(call if_changed_rule,cc_o_c)
	$(call cmd,force_checksrc)
