// `tg network`: the network mod's settings from the command line, checked as the goggles' program checks them
// (mods/network/web/settings.ts); the password is shown only when asked for.
import { AP_ADDRESS, apChannel, bandOf, BANDS, CHANNELS_5G, FALLBACK_COUNTRY, FIELDS, fromConfig, invalid, LIMITS, MODES, problems, pskState, type Band, type Mode, type Network } from "../../../mods/network/web/settings.ts";

/** Flags the command takes besides the settings. */
const OTHER = ["show-psk", "json", "serial", "bundle"];

/** The settings the flags change, checked; an unknown flag or a stray word is refused rather than ignored (a
 *  mistyped password flag must not look like it worked; `--serial S` would leave S a word and the serial unset). */
export function networkChanges(flags: Map<string, string | true>, pos: string[] = []): Partial<Network> {
  // the word itself is not repeated: `--psk secret` puts the password there
  if (pos.length) throw new Error(`unexpected word after the flags: they take their value with = (--ssid=NAME, --psk=PASSWORD, --serial=SERIAL)`);
  // before unknown flags are named: `--psk --my-pass` parses as a bare --psk and a flag that is the password
  for (const field of ["psk", "ap_psk"])
    if (flags.get(field) === true) throw new Error(`--${field} needs a value: --${field}=PASSWORD, or --${field}= for an open network`);
  for (const k of flags.keys()) if (!(FIELDS as readonly string[]).includes(k) && !OTHER.includes(k)) throw new Error(`unknown flag --${k}`);
  const out: Partial<Network> = {};
  for (const field of FIELDS) {
    const v = flags.get(field);
    if (v === undefined) continue;
    if (v === true) throw new Error(`--${field} needs a value`);
    if (field === "channel_5g" && v === "off") {
      if (flags.has("hotspot_5g") && out.hotspot_5g) throw new Error("--channel_5g=off conflicts with --hotspot_5g=on");
      out.hotspot_5g = false;
      continue;
    }
    const why = invalid(field, v);
    if (why) throw new Error(`--${field} ${why}`);
    switch (field) {
      case "mode": out.mode = v as Mode; break;
      case "band": out.band = bandOf(v)!; break;
      case "channel": out.channel = Number(v); break;
      case "hotspot_5g": out.hotspot_5g = ["1", "on", "true"].includes(v); break;
      case "channel_5g": out.channel_5g = v; out.hotspot_5g ??= true; break;
      default: out[field] = v;
    }
  }
  return out;
}

/** The installed network mod's settings; the goggles answer an empty set for a mod they do not have. */
export function installedNetwork(config: Record<string, string>): Network {
  if (!Object.keys(config).length) throw new Error("the tinkerglass on the goggles has no network mod: install a build with it");
  return fromConfig(config);
}

const MODE: Record<Mode, string> = {
  hotspot: "hotspot: the goggles' own Wi-Fi hotspot",
  join: "join: the goggles join a Wi-Fi network",
};
const BAND: Record<Band, string> = {
  both: "both: 2.4 and 5 GHz, any channel",
  "5low": "5low: 5 GHz channels 36 to 48 only (for flying a DJI O3)",
  "5": "5: 5 GHz below 5.725 GHz",
  "24": "24: 2.4 GHz only",
};
const PSK = { default: "the public default: change it (--ap_psk=PASSWORD)", open: "none: an open network", set: "set (--show-psk shows it)" };

/** Human lines; the password only with `showPsk`. */
export function networkText(n: Network, showPsk: boolean): string {
  const lines = [
    `mode:      ${MODE[n.mode]}`,
    `join:      ${n.ssid || "(not set: --ssid=NAME)"}`,
    `join pass: ${showPsk ? (n.psk || "(none)") : n.psk ? "set" : "none"}`,
    `hotspot:   ${n.ap_ssid}`,
    `hot. pass: ${showPsk ? (n.ap_psk || "(none: an open network)") : PSK[pskState(n.ap_psk)]}`,
    `channel:   ${apChannel(n)} (${n.hotspot_5g ? "5 GHz, --channel_5g" : "2.4 GHz, --channel"}, hotspot only)`,
    `band:      ${BAND[n.band]}`,
    `country:   ${n.country || FALLBACK_COUNTRY} (5 GHz hotspot; --country=CC overrides)`,
  ];
  lines.push(`address:   ${n.mode === "hotspot" ? AP_ADDRESS : "given by the network's DHCP"}`);
  for (const [f, why] of Object.entries(problems(n))) lines.push(`warning: the network program refuses the stored --${f}: it ${why}`);
  lines.push(
    "The More → tinkerglass → Mods → Network switch starts or stops the link (the mode only picks which); More → tinkerglass → Mods → Screen Cast uses it while it is up, else USB. A change of mode or settings in use applies at once.",
    "watch:     tg screencast (USB); on the network start it with tg screencast --serve, then use --discover or --host=ADDRESS (no password: anyone on that network can watch)",
  );
  return lines.join("\n");
}

/** For --json: the password's state, its value only with `showPsk`. */
export function networkJson(n: Network, showPsk: boolean) {
  const { psk, ap_psk, ...rest } = n;
  return { ...rest, pskState: pskState(ap_psk), ...(showPsk ? { psk, ap_psk } : {}), address: n.mode === "hotspot" ? AP_ADDRESS : null, problems: problems(n) };
}

export const NETWORK_USAGE = `tg network [--mode=${MODES.join("|")}] [--ssid=JOIN_NAME] [--psk=JOIN_PASSWORD] [--ap_ssid=HOTSPOT_NAME] [--ap_psk=HOTSPOT_PASSWORD] [--hotspot_5g=on|off] [--channel=${LIMITS.channelMin}..${LIMITS.channelMax}] [--channel_5g=${CHANNELS_5G.join("|")}] [--band=${BANDS.join("|")}] [--country=CC] [--show-psk]`;
