# Transmission 4.1.5

This is Transmission 4.1.5, a security and bugfix release. It fixes several security vulnerabilities, the most serious of which affects 32-bit builds. We are not aware of any of them being exploited, but we recommend that all users upgrade promptly, especially on 32-bit systems such as 32-bit Raspberry Pi OS and some NAS devices and routers. This release also fixes UI freezes in the macOS app and other bugs.

## What's New in 4.1.5

### Security

These vulnerabilities were found through automated analysis and by security researchers, who reported them to us privately. We are not aware of any of them being exploted in the wild. To report a security issue in Transmission, please use GitHub's [private vulnerability reporting](https://github.com/transmission/transmission/security/advisories/new).

* Fixed a memory corruption vulnerability in 32-bit builds that a malicious peer could trigger. Reported by @silverdel (Min P. Hong, SEWORKS). ([GHSA-g78f-m68j-jpcj](https://github.com/transmission/transmission/security/advisories/GHSA-g78f-m68j-jpcj))
* Fixed several ways that a malicious peer or crafted network traffic could crash Transmission or make it use excessive memory:
  * [GHSA-qf4r-2hpj-q78p](https://github.com/transmission/transmission/security/advisories/GHSA-qf4r-2hpj-q78p), reported by @Nambers (found with afb) and independently by @D7EAD and @silverdel
  * [GHSA-mg49-3ff7-v2jx](https://github.com/transmission/transmission/security/advisories/GHSA-mg49-3ff7-v2jx), reported by @afldl (the diff/ambidiff security research effort) and independently by @anitaguptaoffice (allyin)
  * [GHSA-mqww-q6jr-6r8w](https://github.com/transmission/transmission/security/advisories/GHSA-mqww-q6jr-6r8w), reported by @silverdel (Min P. Hong, SEWORKS)
  * [GHSA-64w6-85q6-37g8](https://github.com/transmission/transmission/security/advisories/GHSA-64w6-85q6-37g8), reported by @afldl (the diff/ambidiff security research effort)
* Fixed a crash that a malformed RPC request could cause in builds with assertions enabled. Reported by @mzfr. ([GHSA-87jf-vg7p-vwjc](https://github.com/transmission/transmission/security/advisories/GHSA-87jf-vg7p-vwjc))
* Updated the bundled [miniupnpc](http://miniupnp.free.fr/) from 2.3.3 to 2.3.5 to pick up an upstream security fix, which @silverdel brought to our attention. ([#9278](https://github.com/transmission/transmission/pull/9278))

### All Platforms

* Fixed a disk write error, such as a full disk or exceeded quota, making other torrents re-download data endlessly until Transmission restarted. ([#9315](https://github.com/transmission/transmission/pull/9315))
* Fixed Windows and 32-bit builds not noticing when sending data to a peer failed, which could corrupt encrypted peer connections. ([#9085](https://github.com/transmission/transmission/pull/9085))
* Fixed a possible crash when showing a torrent's peers. ([#9208](https://github.com/transmission/transmission/pull/9208))
* Fixed some torrents, or their saved progress, not carrying over when upgrading from Transmission 3.00. ([#9286](https://github.com/transmission/transmission/pull/9286))
* Fixed a rare crash when removing a torrent. ([#9284](https://github.com/transmission/transmission/pull/9284))
* Fixed peers that joined from a magnet link being unable to get a torrent's metadata from you after you edited its trackers. ([#9213](https://github.com/transmission/transmission/pull/9213))
* Fixed a torrent added from a magnet link taking on a different info hash when its metadata was not in canonical form. ([#9288](https://github.com/transmission/transmission/pull/9288))
* Reduced memory use when receiving data from peers. ([#9261](https://github.com/transmission/transmission/pull/9261))

### macOS Client

* Fixed the app freezing (the spinning beachball) while Transmission waits on a slow or busy disk, including while the inspector's Peers tab is open. ([#9211](https://github.com/transmission/transmission/pull/9211), [#9212](https://github.com/transmission/transmission/pull/9212))
* Fixed brief hangs when pausing, resuming, verifying, or adding torrents. ([#9184](https://github.com/transmission/transmission/pull/9184))
* Fixed brief freezes when a download starts new files on a network drive. ([#9209](https://github.com/transmission/transmission/pull/9209))
* Fixed the torrent list clearing its selection when a collapsed group was selected. ([#9210](https://github.com/transmission/transmission/pull/9210))

### Qt Client

* Fixed a delay of up to 75 seconds before the window appeared when starting the app after a reboot. ([#9214](https://github.com/transmission/transmission/pull/9214))
* Fixed the activity filter always resetting to "All" in Qt 5 builds. ([#9192](https://github.com/transmission/transmission/pull/9192))

### GTK Client

* Fixed a delay of up to 75 seconds before the window appeared when starting the app after a reboot. ([#9214](https://github.com/transmission/transmission/pull/9214))

### Web Client

* Fixed a misleading "Connection failed" error when the Add Torrent dialog's destination folder was empty or relative. ([#9179](https://github.com/transmission/transmission/pull/9179))
* Error messages for adding and renaming torrents now include the server's reason. ([#9181](https://github.com/transmission/transmission/pull/9181))
* Fixed edited labels not showing until the next refresh. ([#9181](https://github.com/transmission/transmission/pull/9181))

### transmission-show

* Fixed `--scrape` reporting every successful scrape as an error. ([#9202](https://github.com/transmission/transmission/pull/9202))
* Fixed `--scrape` sometimes hanging. ([#9202](https://github.com/transmission/transmission/pull/9202))
* Fixed a possible crash when listing a torrent's files with `--bytes`. ([#9202](https://github.com/transmission/transmission/pull/9202))

### Everything Else

* Fixed building the Qt client with Qt 6.12. ([#9304](https://github.com/transmission/transmission/pull/9304))

## Thank You!

Last but certainly not least, a big ***Thank You*** to these people who contributed to this release:

### Contributions to All Platforms:

* @webpatser ([Christoph Kempen](https://github.com/webpatser)): Diagnosed the disk cache bug behind endless re-downloading. ([#9049](https://github.com/transmission/transmission/pull/9049))
* @sheepish-ops ([sheepish](https://github.com/sheepish-ops)): Found a reliable way to reproduce the endless re-downloading. ([#5747](https://github.com/transmission/transmission/issues/5747))

### Contributions to Qt Client:

* @HDauven ([Hein Dauven](https://github.com/HDauven)): Fixed the activity filter always resetting to "All" in Qt 5 builds. ([#9192](https://github.com/transmission/transmission/pull/9192))

### Security Reports:

* The security researchers credited in the Security section above, for reporting these vulnerabilities to us privately.
