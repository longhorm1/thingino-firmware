# PTZ part of /etc/onvif.json for the UBIA head and lens. Something at the
# edge of the widest picture comes to the middle after 356 pan steps or 200
# tilt steps; the angles only have to keep those proportions.
/"ptz": {/,/^  }/ {
	s|\("min_step_x": \).*|\11,|
	s|\("min_step_y": \).*|\11,|
	s|\("min_step_z": \).*|\11,|
	s|\("max_step_x": \).*|\13200,|
	s|\("max_step_y": \).*|\11200,|
	s|\("max_step_z": \).*|\1761,|
	s|\("fov_pan": \).*|\179,|
	s|\("fov_tilt": \).*|\144.4,|
	s|\("pan_min": \).*|\1-177.7,|
	s|\("pan_max": \).*|\1177.7,|
	s|\("tilt_min": \).*|\1-66.5,|
	s|\("tilt_max": \).*|\166.5,|
	s|\("get_position": \).*|\1"/usr/sbin/ubia-ptz pos",|
	s|\("is_moving": \).*|\1"/usr/sbin/ubia-ptz moving",|
	s|\("goto_home_position": \).*|\1"/usr/sbin/ubia-ptz home",|
	s|\("set_home_position": \).*|\1"/usr/sbin/ubia-ptz sethome",|
	s|\("jump_to_abs": \).*|\1"/usr/sbin/ubia-ptz abs %f %f %f",|
	s|\("jump_to_rel": \).*|\1"/usr/sbin/ubia-ptz rel %f %f %f",|
	s|\("move_both": \).*|\1"/usr/sbin/ubia-ptz abs %f %f 0",|
	s|\("move_x": \).*|\1"/usr/sbin/ubia-ptz abs %f 0 0",|
	s|\("move_y": \).*|\1"/usr/sbin/ubia-ptz abs 0 %f 0",|
	s|\("move_in": \).*|\1"/usr/sbin/ubia-ptz in",|
	s|\("move_out": \).*|\1"/usr/sbin/ubia-ptz out",|
	s|\("get_presets": \).*|\1"/usr/sbin/ubia-ptz presets",|
	s|\("move_preset": \).*|\1"/usr/sbin/ubia-ptz preset %d",|
	s|\("move_stop": \).*|\1"/usr/sbin/ubia-ptz stop %s",|
	s|\("zoom": \).*|\1true|
}
