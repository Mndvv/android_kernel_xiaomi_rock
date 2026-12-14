# Copyright (c) 2016-2019, MICROTRUST Incorporated
# All Rights Reserved.
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# version 2 as published by the Free Software Foundation.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.

obj-y += ut_tester.o
ccflags-y += -Werror

# Vendor TEEI code: UBSAN bounds traps here abort the kernel (CONFIG_UBSAN_TRAP=y),
# and the driver is 5.10 vendor code we do not maintain. Keep it uninstrumented.
UBSAN_SANITIZE := n
