#/**
# Copyright (c) 2024 Xvisor contributors.
# All rights reserved.
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2, or (at your option)
# any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software
# Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
#
# @file objects.mk
# @brief list of ARM arch specific PCI related files
# */

board-common-objs-$(CONFIG_PCI) += buses/pci/pci_board.o

pci_board-y += pci-common.o

%/pci_board.o: $(foreach obj,$(pci_board-y),%/$(obj))
	$(call merge_objs,$@,$^)

%/pci_board.dep: $(foreach dep,$(pci_board-y:.o=.dep),%/$(dep))
	$(call merge_deps,$@,$^)
