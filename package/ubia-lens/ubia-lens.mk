################################################################################
#
# ubia-lens: zoom, focus, head and light control for UBIA cameras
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
	$(INSTALL) -D -m 0755 $(@D)/ubia-ptz $(TARGET_DIR)/usr/sbin/ubia-ptz
	$(INSTALL) -D -m 0755 $(@D)/ubia-light $(TARGET_DIR)/usr/sbin/ubia-light
	$(INSTALL) -D -m 0755 $(@D)/S30ubia-light $(TARGET_DIR)/etc/init.d/S30ubia-light
	$(INSTALL) -D -m 0755 $(@D)/S35ubia-lens $(TARGET_DIR)/etc/init.d/S35ubia-lens
	$(INSTALL) -D -m 0755 $(@D)/S60ubia-focus $(TARGET_DIR)/etc/init.d/S60ubia-focus
endef

# thingino-onvif installs onvif.json with its own ranges and commands.
define UBIA_LENS_ONVIF_PTZ
	if [ -f $(TARGET_DIR)/etc/onvif.json ]; then \
		sed -i -f $(UBIA_LENS_PKGDIR)/files/onvif-ptz.sed $(TARGET_DIR)/etc/onvif.json; \
	fi
endef
UBIA_LENS_TARGET_FINALIZE_HOOKS += UBIA_LENS_ONVIF_PTZ

# The preview page of thingino-webui zooms by cropping; use the lens instead.
define UBIA_LENS_WEB_ZOOM
	if [ -f $(TARGET_DIR)/var/www/x/zoom.cgi ]; then \
		$(INSTALL) -m 0755 $(UBIA_LENS_PKGDIR)/files/zoom.cgi $(TARGET_DIR)/var/www/x/zoom.cgi; \
	fi
	if [ -f $(TARGET_DIR)/var/www/a/zoom.js ]; then \
		sed -i -e 's/^\( *\)\[4000, "4x"\],$$/&\n\1[6000, "6x"],\n\1[8000, "8x"],\n\1[9600, "9.6x"],/' \
			-e 's/Select digital zoom/Select zoom/' $(TARGET_DIR)/var/www/a/zoom.js; \
	fi
endef
UBIA_LENS_TARGET_FINALIZE_HOOKS += UBIA_LENS_WEB_ZOOM

$(eval $(generic-package))
