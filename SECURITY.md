# Security

## Reporting a vulnerability

Please **don't open a public issue** for security problems. Use GitHub's private reporting instead: the repo's **Security** tab → **Report a vulnerability**. Include what is affected, how to reproduce it, and what an attacker could do.

## What thepuk stores and where

| Secret | Where | Who can get it |
|---|---|---|
| Grok Bot sign-in token | The puck's NVS (flash), **sealed** with a per-device key | Not from a raw flash dump. Someone with physical USB access who flashes their own firmware can read it |
| Optional xAI API key | Same | Same; the setup page only shows it masked |
| Wi-Fi passwords | Same | Same |
| Setup hotspot password | Same, random per puck | Same, and shown in the setup QR code (or when holding the setup screen) |

## Known limits, by design

- **The setup page has no login.** Anyone on the same LAN can open `http://thepuk.local`, change settings, sign the puck out, or replace the xAI key (it never shows the existing key in full). Keep the puck on a network you trust.
- **Secrets are sealed, without secure boot.** Each secret is sealed with AES-256-GCM under a key derived from a per-device HMAC eFuse key that firmware can use via hardware HMAC without ever reading raw key bytes. A raw copy of flash gives nothing away, but someone holding the puck can flash their own firmware that uses the same eFuse key. Use a dedicated, revocable xAI API key.
- **Firmware isn't signed**, and anyone with USB access can flash it.
- **HTTPS to Grok Bot and xAI is verified** against ESP-IDF's certificate bundle.
- **Anything compiled in is readable:** `CONFIG_THEPUK_DEFAULT_XAI_KEY` and `CONFIG_THEPUK_DEFAULT_WIFI_PASS` end up in the firmware binary. Leave them empty for any build you share.

## Unofficial protocol

thepuk uses the Grok Bot desktop app's private protocol with your own account. It doesn't bypass authentication, and it only does what the app can do for that account. Reports about the Grok Bot or xAI services themselves belong with those services, not here.
