# SoundBridge: next release plan

Draft for Lusi, 25 December 2026. Proposed version: v1.6.0 (assumes the latest release is v1.5.0).

## Scope

| Item | Decision | Status |
| --- | --- | --- |
| Auto-reconnect | In this release | Not confirmed as started |
| Update alert | In this release | Not confirmed as started |
| Auto-delay (called auto-drift earlier) | Later, after a small test | Undecided |

## Auto-reconnect

**Goal:** a device in the active template that disconnects and returns starts playing the shared audio again, with no clicks.

- Detect device changes with `IMMNotificationClient`.
- Match devices by endpoint ID, not display name.
- Restart only the returning output.
- Restore its saved volume and delay.
- Retry a few times if the device is not ready.

**Done when:**

- Other outputs keep playing while one device drops and returns.
- An output the user removed does not come back.
- Nothing restarts after the user presses Stop.
- After a template switch, only devices in the new template reconnect.
- Repeated connect and disconnect does not crash the app.
- Loss of the source device is handled clearly.
- A change of the Windows default device does not play audio twice.

## Update alert

**Goal:** installed copies tell users that a newer version exists.

- Check the latest GitHub release at most once a day.
- Compare it with the installed version.
- Show a banner with a Download button that opens the release page.
- Stay silent when offline.
- Add a setting to turn the check off.

**Done when:** a test build with a lower version number shows the banner, and a build with the current version does not.

**Limit:** copies without an update checker cannot be alerted. Those users must download this release manually.

## Release checklist

- [ ] Test what happens today when an output is unplugged during playback.
- [ ] Raise the version in the `.csproj` and the installer.
- [ ] Keep the same WiX `UpgradeCode` and use `MajorUpgrade`.
- [ ] Install over the old version and confirm settings survive.
- [ ] Test with wired, USB and Bluetooth devices.
- [ ] Update the README, including the new network check.
- [ ] Publish a full GitHub release tagged `v1.6.0`, not a draft or pre-release.
- [ ] Tell existing users to download it.

## Open questions

- Should auto-reconnect be on by default?
- What other new ideas belong in this release, and what can wait?
