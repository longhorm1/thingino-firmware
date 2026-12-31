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
	$(TARGET_CC) $(TARGET_CFLAGS) -std=c99 -D_DEFAULT_SOURCE -D_FILE_OFFSET_BITS=64 \
		-Wall -Wextra $(TARGET_LDFLAGS) -o $(@D)/ubia-recordings $(@D)/ubia-recordings.c
	# -rdynamic: the detector library is to find the open and ioctl in here
	$(TARGET_CC) $(TARGET_CFLAGS) -U_FORTIFY_SOURCE -std=gnu99 -Wall -Wextra -rdynamic \
		$(TARGET_LDFLAGS) -o $(@D)/ubia-track $(@D)/ubia-track.c -ldl -lm
	$(TARGET_CC) $(TARGET_CFLAGS) -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra \
		$(TARGET_LDFLAGS) -o $(@D)/ubia-head $(@D)/ubia-head.c -lpthread
endef

define UBIA_LENS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/ubia-lens $(TARGET_DIR)/usr/sbin/ubia-lens
	$(INSTALL) -D -m 0755 $(@D)/ubia-ptz $(TARGET_DIR)/usr/sbin/ubia-ptz
	$(INSTALL) -D -m 0755 $(@D)/ubia-light $(TARGET_DIR)/usr/sbin/ubia-light
	$(INSTALL) -D -m 0755 $(@D)/ubia-quality $(TARGET_DIR)/usr/sbin/ubia-quality
	$(INSTALL) -D -m 0755 $(@D)/ubia-scan $(TARGET_DIR)/usr/sbin/ubia-scan
	$(INSTALL) -D -m 0755 $(@D)/ubia-recordings $(TARGET_DIR)/usr/sbin/ubia-recordings
	$(INSTALL) -D -m 0755 $(@D)/ubia-track $(TARGET_DIR)/usr/sbin/ubia-track
	$(INSTALL) -D -m 0755 $(@D)/ubia-head $(TARGET_DIR)/usr/sbin/ubia-head
	# for the detector libraries of ubia-track, which everybody has to take
	# from the stock firmware of their own camera (docs/hardware/ubia-zeratul)
	$(INSTALL) -D -m 0755 $(STAGING_DIR)/usr/lib/libstdc++.so.6 $(TARGET_DIR)/usr/lib/ubia/libstdc++.so.6
	$(INSTALL) -D -m 0755 $(@D)/recordings.cgi $(TARGET_DIR)/var/www/x/recordings.cgi
	$(INSTALL) -D -m 0644 $(@D)/nagrania.html $(TARGET_DIR)/var/www/nagrania.html
	$(INSTALL) -D -m 0755 $(@D)/S30ubia-light $(TARGET_DIR)/etc/init.d/S30ubia-light
	$(INSTALL) -D -m 0755 $(@D)/S32ubia-csi $(TARGET_DIR)/etc/init.d/S32ubia-csi
	$(INSTALL) -D -m 0755 $(@D)/S33ubia-wake $(TARGET_DIR)/etc/init.d/S33ubia-wake
	$(INSTALL) -D -m 0755 $(@D)/S35ubia-lens $(TARGET_DIR)/etc/init.d/S35ubia-lens
	$(INSTALL) -D -m 0755 $(@D)/S60ubia-focus $(TARGET_DIR)/etc/init.d/S60ubia-focus
	$(INSTALL) -D -m 0755 $(@D)/S61ubia-record $(TARGET_DIR)/etc/init.d/S61ubia-record
	$(INSTALL) -D -m 0755 $(@D)/S62ubia-battery $(TARGET_DIR)/etc/init.d/S62ubia-battery
	$(INSTALL) -D -m 0755 $(@D)/S63ubia-track $(TARGET_DIR)/etc/init.d/S63ubia-track
	$(INSTALL) -D -m 0755 $(@D)/S64ubia-eco $(TARGET_DIR)/etc/init.d/S64ubia-eco
	$(INSTALL) -D -m 0755 $(@D)/S98ubia-lens2 $(TARGET_DIR)/etc/init.d/S98ubia-lens2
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

# After the login go back to the recordings page, if that asked for it.
define UBIA_LENS_WEB_LOGIN
	if [ -f $(TARGET_DIR)/var/www/login.html ]; then \
		sed -i "s|window.location.href = '/';|window.location.href = sessionStorage.getItem('ubia.back') === '/nagrania.html' ? '/nagrania.html' : '/';|" \
			$(TARGET_DIR)/var/www/login.html; \
	fi
endef
UBIA_LENS_TARGET_FINALIZE_HOOKS += UBIA_LENS_WEB_LOGIN

# With two lenses rvd cannot start twice in one boot: reboot instead.
define UBIA_LENS_RAPTOR_RESTART
	f=$(TARGET_DIR)/etc/init.d/S31raptor; \
	if [ -f $$f ] && ! grep -q ubia_reboot $$f; then \
		awk -f $(UBIA_LENS_PKGDIR)/files/raptor-two-lenses.awk $$f > $(BUILD_DIR)/S31raptor.ubia && \
		$(INSTALL) -m 0755 $(BUILD_DIR)/S31raptor.ubia $$f; \
	fi
endef
UBIA_LENS_TARGET_FINALIZE_HOOKS += UBIA_LENS_RAPTOR_RESTART

# Settings of raptor.conf that raptor.config has no symbols for.
define UBIA_LENS_RAPTOR_CONF
	if [ -f $(TARGET_DIR)/etc/raptor.conf ]; then \
		$(SHELL) $(UBIA_LENS_PKGDIR)/files/raptor-conf.sh $(TARGET_DIR)/etc/raptor.conf; \
	fi
endef
UBIA_LENS_TARGET_FINALIZE_HOOKS += UBIA_LENS_RAPTOR_CONF

# After sleep and reboot the head need not look for its stops again.
define UBIA_LENS_KEEP_POSITION
	f=$(TARGET_DIR)/etc/init.d/S59motor; \
	if [ -f $$f ] && ! grep -q ubia-head $$f; then \
		awk -f $(UBIA_LENS_PKGDIR)/files/motor-keep-position.awk $$f > $(BUILD_DIR)/S59motor.ubia && \
		$(INSTALL) -m 0755 $(BUILD_DIR)/S59motor.ubia $$f; \
	fi
endef
UBIA_LENS_TARGET_FINALIZE_HOOKS += UBIA_LENS_KEEP_POSITION

$(eval $(generic-package))
