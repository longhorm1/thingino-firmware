################################################################################
#
# ubia-lens: zoom and focus daemon for UBIA cameras
#
################################################################################

UBIA_LENS_SITE_METHOD = local
UBIA_LENS_SITE = $(BR2_EXTERNAL_THINGINO_PATH)/package/ubia-lens/files
UBIA_LENS_LICENSE = MIT

define UBIA_LENS_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
		$(TARGET_LDFLAGS) -o $(@D)/ubia-lens $(@D)/ubia-lens.c
endef

define UBIA_LENS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/ubia-lens $(TARGET_DIR)/usr/sbin/ubia-lens
	$(INSTALL) -D -m 0755 $(@D)/S35ubia-lens $(TARGET_DIR)/etc/init.d/S35ubia-lens
endef

$(eval $(generic-package))
