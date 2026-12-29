################################################################################
#
# hi3861-ubia: Wi-Fi and power-MCU daemon for UBIA cameras with a Hi3861L
#
################################################################################

HI3861_UBIA_SITE_METHOD = local
HI3861_UBIA_SITE = $(BR2_EXTERNAL_THINGINO_PATH)/package/hi3861-ubia/files
HI3861_UBIA_LICENSE = MIT

define HI3861_UBIA_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
		$(TARGET_LDFLAGS) -o $(@D)/hi3861-ubia $(@D)/hi3861-ubia.c
endef

define HI3861_UBIA_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/hi3861-ubia $(TARGET_DIR)/usr/sbin/hi3861-ubia
	$(INSTALL) -D -m 0755 $(@D)/hi3861-time $(TARGET_DIR)/usr/sbin/hi3861-time
	$(INSTALL) -D -m 0755 $(@D)/S10hi3861-ubia $(TARGET_DIR)/etc/init.d/S10hi3861-ubia
	$(INSTALL) -D -m 0755 $(@D)/S50hi3861-time $(TARGET_DIR)/etc/init.d/S50hi3861-time
endef

$(eval $(generic-package))
