/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Made by tools/sync-schemas.py from the RadioHead app's apps/radiohead/schema (yealink-t4x-apps 1825d96 2026-12-21). Do not edit: sync again. */
(function (root) {
  root.CPE = root.CPE || {};
  root.CPE.schemaSource = "1825d96 2026-12-21";
  root.CPE.schemas = {
 "urn:yealink-t48s:radio:allstar:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:allstar:1",
  "title": "RadioHead code plug, AllStarLink section version 1",
  "description": "modes.allstar in a code plug of format version 2. Keys not described here are allowed and must be kept. The app connects as an app, not a node: with App Authentication the station's callsign is station.callsign and the portal password is the allstar-net server's. See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "client_id": {
    "type": "string",
    "pattern": "^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$",
    "description": "This app's client id for App Authentication: a version 4 UUID the app makes once and keeps. Leave it to the app."
   },
   "contacts": {
    "type": "array",
    "description": "Nodes, by number. The app uses the first 256 with an id of their own and a node number; the rest are kept.",
    "items": {
     "$ref": "#/$defs/contact"
    }
   },
   "channels": {
    "type": "array",
    "description": "The app uses channels that go through a server (module allstar-net) to a contact, up to 100 channels of every mode together; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "contact": {
    "type": "object",
    "required": [
     "id",
     "node"
    ],
    "properties": {
     "id": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id"
     },
     "name": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/name"
     },
     "node": {
      "type": "string",
      "pattern": "^[0-9]{1,7}$",
      "description": "The node's number. Its address comes from the AllStarLink directory (DNS), unless host is given."
     },
     "host": {
      "type": "string",
      "maxLength": 63,
      "description": "A private node's address, or one not in the directory."
     },
     "port": {
      "type": "integer",
      "minimum": 1,
      "maximum": 65535,
      "default": 4569,
      "description": "With host: its IAX2 port."
     }
    }
   },
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "required": [
     "contact"
    ],
    "properties": {
     "contact": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id",
      "description": "The node to connect to, by contact id. Part of where to connect, so changing channel connects again."
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:codeplug:2": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:codeplug:2",
  "title": "RadioHead code plug, format version 2",
  "description": "The RadioHead app's code plug (codeplug.json): the station, settings, devices and servers every mode shares, and a section for each mode under modes. Keys not described here are allowed and must be kept: the app writes them back as they came. See README.md beside this file.",
  "type": "object",
  "required": [
   "format",
   "version"
  ],
  "properties": {
   "format": {
    "const": "radio-codeplug"
   },
   "version": {
    "const": 2,
    "description": "The file's own version: what the top level means. The app refuses a file newer than it knows."
   },
   "station": {
    "type": "object",
    "description": "What every mode uses.",
    "properties": {
     "callsign": {
      "type": "string",
      "maxLength": 15,
      "description": "Sent to servers when logging in, and M17's source address: for M17 it must be up to 9 of A-Z, 0-9, -, / and ."
     }
    }
   },
   "settings": {
    "type": "object",
    "description": "What is not about a mode.",
    "properties": {
     "tx_timeout": {
      "type": "integer",
      "minimum": 1,
      "maximum": 600,
      "default": 180,
      "description": "Seconds a transmission may last. Out of range: 180."
     },
     "tx_audio": {
      "enum": [
       "mic",
       "tone"
      ],
      "default": "mic",
      "description": "tone sends a test tone instead of the microphone."
     },
     "channel": {
      "$ref": "#/$defs/id",
      "description": "The channel last used, by id. The app writes it when the channel changes."
     },
     "zone": {
      "$ref": "#/$defs/id",
      "description": "The zone in use, by id; missing: every channel. The app writes it when the owner changes zone."
     },
     "volume": {
      "type": "integer",
      "minimum": 0,
      "maximum": 15,
      "default": 12,
      "description": "The app's own volume, 2 dB a step on the loudspeaker. The app writes it when the owner changes it."
     },
     "codecs": {
      "type": "object",
      "description": "Who does each codec. auto (or missing): the AMBE vocoder device first, else an installed codec module that offers it. device: the AMBE vocoder device only. Otherwise a codec module's id, as radiohead.codec2: that module only, and the modes needing the codec say so if it is not installed.",
      "properties": {
       "dmr-ambe": {
        "$ref": "#/$defs/codec_use",
        "description": "DMR and YSF."
       },
       "dstar-ambe": {
        "$ref": "#/$defs/codec_use",
        "description": "D-STAR."
       },
       "codec2-3200": {
        "type": "string",
        "pattern": "^(auto|(?!device$)[a-z0-9][a-z0-9._-]{0,46})$",
        "default": "auto",
        "description": "M17: auto, or a module's id. No vocoder device does Codec2."
       }
      }
     }
    }
   },
   "devices": {
    "type": "array",
    "description": "How to recognise each device. The app uses the first 8.",
    "maxItems": 8,
    "items": {
     "$ref": "#/$defs/device"
    }
   },
   "servers": {
    "type": "array",
    "description": "Network servers, found by the device module that speaks their protocol. The app uses the first 16.",
    "maxItems": 16,
    "items": {
     "$ref": "#/$defs/server"
    }
   },
   "modes": {
    "type": "object",
    "description": "One section per mode, keyed by the mode's id. A section for a mode the app does not have is kept and written back unchanged.",
    "properties": {
     "dmr": {
      "$ref": "urn:yealink-t48s:radio:dmr:1"
     },
     "ysf": {
      "$ref": "urn:yealink-t48s:radio:ysf:1"
     },
     "dstar": {
      "$ref": "urn:yealink-t48s:radio:dstar:1"
     },
     "sdr": {
      "$ref": "urn:yealink-t48s:radio:sdr:1"
     },
     "m17": {
      "$ref": "urn:yealink-t48s:radio:m17:1"
     },
     "echolink": {
      "$ref": "urn:yealink-t48s:radio:echolink:1"
     },
     "allstar": {
      "$ref": "urn:yealink-t48s:radio:allstar:1"
     }
    },
    "additionalProperties": {
     "type": "object",
     "properties": {
      "version": {
       "type": "integer",
       "minimum": 1
      },
      "channels": {
       "type": "array",
       "items": {
        "$ref": "#/$defs/channel_base"
       }
      }
     }
    }
   },
   "zones": {
    "type": "array",
    "description": "Groups of channels, of any mode; a channel may be in several. The phone's memory list shows one zone's channels, of every mode in its order, or every channel of the mode in use. Written back as they came.",
    "items": {
     "type": "object",
     "required": [
      "id"
     ],
     "properties": {
      "id": {
       "$ref": "#/$defs/id"
      },
      "name": {
       "$ref": "#/$defs/name"
      },
      "channels": {
       "type": "array",
       "items": {
        "$ref": "#/$defs/id"
       }
      }
     }
    }
   }
  },
  "$defs": {
   "codec_use": {
    "type": "string",
    "pattern": "^[a-z0-9][a-z0-9._-]{0,46}$",
    "default": "auto",
    "description": "auto, device, or a codec module's id."
   },
   "id": {
    "type": "string",
    "minLength": 1,
    "maxLength": 23,
    "description": "A record's id: what other records refer to. Channel ids are unique across the whole file, of every mode."
   },
   "name": {
    "type": "string",
    "maxLength": 39,
    "description": "Shown to the owner. Longer is cut short."
   },
   "device": {
    "type": "object",
    "required": [
     "id",
     "module"
    ],
    "properties": {
     "id": {
      "$ref": "#/$defs/id"
     },
     "name": {
      "$ref": "#/$defs/name"
     },
     "module": {
      "type": "string",
      "maxLength": 23,
      "description": "The module that drives it, e.g. mmdvm-net (DMR network), m17-net (M17 network), ambe (vocoder) or rfoundry (a RadioFoundry radio on its programming cable, found by the cable's USB vid and pid: RADIOFOUNDRY.md)."
     },
     "server": {
      "$ref": "#/$defs/id",
      "description": "A network device's active server, by id."
     },
     "connection": {
      "type": "object",
      "description": "How the device is found. Never a path such as ttyUSB0.",
      "properties": {
       "type": {
        "enum": [
         "usb",
         "udp"
        ],
        "description": "usb (the default): a device on the phone's USB, by vid and pid. udp: an AMBEserver on the network, at host and port."
       },
       "vid": {
        "type": "integer",
        "minimum": 0,
        "maximum": 65535,
        "description": "USB vendor id; missing or 0 matches any."
       },
       "pid": {
        "type": "integer",
        "minimum": 0,
        "maximum": 65535,
        "description": "USB product id; missing or 0 matches any."
       },
       "product": {
        "type": "string",
        "maxLength": 31,
        "description": "Part of the USB product name."
       },
       "host": {
        "type": "string",
        "maxLength": 63,
        "description": "udp: an AMBEserver (a DV3000 on the network, or AMBEserverPP), by name or address. The vocoder's packets go to it, one to a datagram."
       },
       "port": {
        "type": "integer",
        "minimum": 1,
        "maximum": 65535,
        "default": 2460,
        "description": "udp: the AMBEserver's port."
       }
      }
     }
    }
   },
   "server": {
    "type": "object",
    "required": [
     "id",
     "module"
    ],
    "anyOf": [
     {
      "required": [
       "host"
      ]
     },
     {
      "required": [
       "url"
      ]
     }
    ],
    "properties": {
     "id": {
      "$ref": "#/$defs/id"
     },
     "name": {
      "$ref": "#/$defs/name"
     },
     "module": {
      "type": "string",
      "maxLength": 23,
      "description": "The protocol: mmdvm-net for a DMR master or XLX reflector (MMDVM homebrew), ysf-net for a YSF reflector, dstar-net for a D-STAR reflector (DExtra or DCS), an SDR service (ubersdr) for a receiver, m17-net for an M17 reflector, echolink-net for an EchoLink addressing server, allstar-net for AllStarLink as an app."
     },
     "host": {
      "type": "string",
      "minLength": 1,
      "maxLength": 63
     },
     "port": {
      "type": "integer",
      "minimum": 1,
      "maximum": 65535,
      "description": "Missing: 62031 for mmdvm-net, 42000 for ysf-net, 30001 for dstar-net over DExtra and 30051 over DCS, 17000 for m17-net, 5200 for echolink-net, 443 for allstar-net."
     },
     "password": {
      "type": "string",
      "maxLength": 63,
      "description": "Kept in the file in plain text."
     },
     "options": {
      "type": "string",
      "maxLength": 127,
      "description": "mmdvm-net: login options sent as RPTO, e.g. TS2=2350;"
     },
     "rtp_port": {
      "type": "integer",
      "minimum": 1,
      "maximum": 65534,
      "description": "echolink-net, for testing: the UDP port the app listens on, RTCP the next. Missing: 5198, as EchoLink needs."
     },
     "peer_rtp_port": {
      "type": "integer",
      "minimum": 1,
      "maximum": 65534,
      "description": "echolink-net, for testing: the node's UDP port. Missing: 5198."
     },
     "login": {
      "enum": [
       "challenge",
       "plain"
      ],
      "default": "challenge",
      "description": "echolink-net: challenge (the default) answers the server's challenge with an MD5 hash, so the password never travels; plain is the old login, which sends it as it is."
     },
     "proxy_host": {
      "type": "string",
      "maxLength": 63,
      "description": "echolink-net: an EchoLink proxy to go through. All of EchoLink then travels over one TCP connection to it, so UDP 5198 and 5199 need not reach the phone. Missing: a public proxy, chosen by the app from EchoLink's list as EchoLink's own program does, the nearest first; empty: none, direct, for a phone those ports reach."
     },
     "proxy_port": {
      "type": "integer",
      "minimum": 1,
      "maximum": 65535,
      "description": "echolink-net: the proxy's port. Missing: 8100."
     },
     "url": {
      "type": "string",
      "maxLength": 159,
      "description": "An SDR receiver's address, http:// or https://, as http://ubersdr.lan/."
     },
     "protocol": {
      "enum": [
       "dextra",
       "dcs"
      ],
      "description": "dstar-net: how to reach the reflector. Missing: dcs if the designator starts DCS, else dextra (XRF and XLX reflectors)."
     },
     "auth": {
      "enum": [
       "app",
       "iax"
      ],
      "default": "app",
      "description": "allstar-net: app is App Authentication, with the station's AllStarLink portal callsign and this server's password; iax is a fixed IAX user the node has given you (iax_user), the password then its secret."
     },
     "iax_user": {
      "type": "string",
      "maxLength": 31,
      "description": "allstar-net: the node's IAX user. Missing: allstar-public."
     },
     "token_url": {
      "type": "string",
      "maxLength": 159,
      "description": "allstar-net, for testing: App Authentication's address. Missing: https://api.allstarlink.org/v1/appauth/request."
     },
     "proxy_password": {
      "type": "string",
      "maxLength": 63,
      "description": "echolink-net: the proxy's password. Missing: PUBLIC, as public proxies use."
     },
     "designator": {
      "type": "string",
      "pattern": "^[A-Z0-9/.-]{1,8}$",
      "description": "m17-net: the reflector's name, e.g. M17-XYZ. A call to ALL is then addressed to the module as M17-XYZ C, which older reflectors need to pass it on."
     }
    }
   },
   "channel_base": {
    "type": "object",
    "description": "What every mode's channels share. A channel reaches the other end over rf (a device that tunes) or a server.",
    "required": [
     "id",
     "number"
    ],
    "properties": {
     "id": {
      "$ref": "#/$defs/id"
     },
     "number": {
      "type": "integer",
      "minimum": 1,
      "description": "Typed on the keypad. Unique across the whole file, not per mode."
     },
     "name": {
      "$ref": "#/$defs/name"
     },
     "server": {
      "$ref": "#/$defs/id",
      "description": "Over the network, through this server. Missing: the active one."
     },
     "device": {
      "$ref": "#/$defs/id",
      "description": "A preference; missing, the app picks one."
     },
     "rf": {
      "type": "object",
      "description": "Over the air. Not used by the app yet: such channels are kept and not shown.",
      "properties": {
       "frequency": {
        "type": "integer",
        "minimum": 1,
        "description": "Receive, in Hz."
       },
       "tx_offset": {
        "type": "integer",
        "description": "Hz; transmit is frequency + tx_offset."
       },
       "bandwidth": {
        "type": "integer",
        "minimum": 1
       },
       "power": {
        "type": "string"
       }
      }
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:dmr:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:dmr:1",
  "title": "RadioHead code plug, DMR section version 1",
  "description": "modes.dmr in a code plug of format version 2. Keys not described here are allowed and must be kept. See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "radio_id": {
    "type": "integer",
    "minimum": 1,
    "maximum": 999999999,
    "description": "The station's DMR id, sent to servers: 7 digits, or 9 with a hotspot suffix."
   },
   "id_lookup": {
    "type": "string",
    "maxLength": 239,
    "description": "Where the names of callers not in the contacts are asked for, one at a time: the caller's id is appended. The answer is kept in memory only. Missing: dv-lists (https://dv-lists.big-cdn.com/v1/dmr/id/, from RadioID); empty: callers are shown by id."
   },
   "contacts": {
    "type": "array",
    "description": "Who to talk to. The app uses the first 256 with an id of their own; the rest are kept. Calls heard are named from these; any other caller is shown by the id received, and named once id_lookup answers.",
    "items": {
     "$ref": "#/$defs/contact"
    }
   },
   "rx_groups": {
    "type": "array",
    "description": "Not used by the app yet; kept.",
    "items": {
     "type": "object",
     "properties": {
      "id": {
       "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id"
      },
      "name": {
       "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/name"
      },
      "contacts": {
       "type": "array",
       "items": {
        "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id"
       }
      }
     }
    }
   },
   "channels": {
    "type": "array",
    "description": "The app uses up to 100 channels that go through a server and name a contact it has; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "contact": {
    "type": "object",
    "required": [
     "id",
     "number"
    ],
    "properties": {
     "id": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id"
     },
     "name": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/name"
     },
     "call": {
      "enum": [
       "group",
       "private"
      ],
      "default": "group",
      "description": "group: a talkgroup. private: a person or a service."
     },
     "number": {
      "type": "integer",
      "minimum": 1,
      "maximum": 16777215,
      "description": "The talkgroup or DMR id (24 bits)."
     }
    }
   },
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "required": [
     "contact"
    ],
    "properties": {
     "slot": {
      "enum": [
       1,
       2
      ],
      "default": 1,
      "description": "The DMR time slot."
     },
     "contact": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id",
      "description": "Who to talk to, by contact id."
     },
     "colour_code": {
      "type": "integer",
      "minimum": 0,
      "maximum": 15,
      "description": "Over rf only; kept."
     },
     "rx_group": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id",
      "description": "Not used yet; kept."
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:dstar:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:dstar:1",
  "title": "RadioHead code plug, D-STAR section version 1",
  "description": "modes.dstar in a code plug of format version 2: D-STAR through a reflector, over DExtra or DCS (the server's protocol). MY is station.callsign, up to 7 characters. Keys not described here are allowed and must be kept. See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "message": {
    "type": "string",
    "maxLength": 20,
    "description": "The text message sent in the slow data, and in DCS's packets."
   },
   "suffix": {
    "type": "string",
    "maxLength": 4,
    "description": "MY's suffix, as T48."
   },
   "channels": {
    "type": "array",
    "description": "The app uses channels that go through a server (module dstar-net) to a reflector module, up to 100 channels of every mode together; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "required": [
     "reflector_module"
    ],
    "properties": {
     "reflector_module": {
      "type": "string",
      "pattern": "^[A-Z]$",
      "description": "The reflector's module. Part of the connection, so changing channel connects again."
     },
     "ur": {
      "type": "string",
      "maxLength": 8,
      "default": "CQCQCQ",
      "description": "UR, who the call is for. CQCQCQ on a reflector."
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:echolink:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:echolink:1",
  "title": "RadioHead code plug, EchoLink section version 1",
  "description": "modes.echolink in a code plug of format version 2. Keys not described here are allowed and must be kept. The station's callsign is station.callsign, which EchoLink must have validated; the password is the echolink-net server's. See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "name": {
    "type": "string",
    "maxLength": 39,
    "description": "The operator's name, sent to each node with the callsign."
   },
   "location": {
    "type": "string",
    "maxLength": 30,
    "description": "Where the station is, told to the addressing server: ASCII, up to 30 characters."
   },
   "accept_calls": {
    "type": "boolean",
    "default": true,
    "description": "Answer a station that calls us, when not in a QSO: the station is ONLINE then, else BUSY. A caller is checked with the addressing server first."
   },
   "contacts": {
    "type": "array",
    "description": "Stations, links, repeaters and conferences, by callsign. The app uses the first 256 with an id of their own and a callsign; the rest are kept.",
    "items": {
     "$ref": "#/$defs/contact"
    }
   },
   "channels": {
    "type": "array",
    "description": "The app uses channels that go through a server (module echolink-net) to a contact, up to 100 channels of every mode together; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "callsign": {
    "type": "string",
    "pattern": "^[A-Za-z0-9*/.-]{1,15}$",
    "description": "An EchoLink callsign: a station (N0CALL), a link or repeater (N0CALL-L, N0CALL-R) or a conference (*ECHOTEST*). Up to 15 of A-Z, 0-9, *, -, / and ."
   },
   "contact": {
    "type": "object",
    "required": [
     "id",
     "callsign"
    ],
    "properties": {
     "id": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id"
     },
     "name": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/name"
     },
     "callsign": {
      "$ref": "#/$defs/callsign",
      "description": "The node to connect to, looked up by callsign on the addressing server."
     },
     "node": {
      "type": "integer",
      "minimum": 1,
      "description": "Its EchoLink node number, for people: shown, not used to connect."
     }
    }
   },
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "required": [
     "contact"
    ],
    "properties": {
     "contact": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id",
      "description": "The node to hold a QSO with, by contact id. Part of where to connect, so changing channel connects again."
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:m17:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:m17:1",
  "title": "RadioHead code plug, M17 section version 1",
  "description": "modes.m17 in a code plug of format version 2. Keys not described here are allowed and must be kept. The station's callsign is station.callsign, which must be one M17 can carry (up to 9 of A-Z, 0-9, -, / and .). See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "contacts": {
    "type": "array",
    "description": "Who to talk to, by callsign. The app uses the first 256 with an id of their own and a callsign; the rest are kept. Calls heard are named from these; any other caller is shown by the callsign received.",
    "items": {
     "$ref": "#/$defs/contact"
    }
   },
   "channels": {
    "type": "array",
    "description": "The app uses channels that go through a server (module m17-net), name a reflector module and a contact it has, up to 100 channels of every mode together; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "callsign": {
    "type": "string",
    "pattern": "^(@?ALL|#[A-Za-z0-9/.-][A-Za-z0-9 /.-]{0,7}|[A-Za-z0-9/.-][A-Za-z0-9 /.-]{0,8})$",
    "description": "An M17 address as text: up to 9 of A-Z, 0-9, -, / and . (spaces inside, as in M17-XYZ C), or # and up to 8 more for the extended range a reflector's services use, as in #PARROT. ALL, or @ALL, is everyone (the BROADCAST address)."
   },
   "contact": {
    "type": "object",
    "required": [
     "id",
     "callsign"
    ],
    "properties": {
     "id": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id"
     },
     "name": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/name"
     },
     "callsign": {
      "$ref": "#/$defs/callsign",
      "description": "The destination: a station, ALL, or a service such as #PARROT."
     }
    }
   },
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "required": [
     "reflector_module",
     "contact"
    ],
    "properties": {
     "reflector_module": {
      "type": "string",
      "pattern": "^[A-Z]$",
      "description": "The reflector's module to connect to, A to Z: part of where to connect, so changing it connects again."
     },
     "can": {
      "type": "integer",
      "minimum": 0,
      "maximum": 15,
      "default": 0,
      "description": "Channel access number, sent with each transmission."
     },
     "contact": {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/id",
      "description": "Who to talk to, by contact id: the transmission's destination."
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:sdr:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:sdr:1",
  "title": "RadioHead code plug, SDR section version 1",
  "description": "modes.sdr in a code plug of format version 2: channels on a software-defined receiver on the network (a server whose module is an SDR service, as ubersdr), receive only, 0 to 30 MHz. Keys not described here are allowed and must be kept. See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "directory": {
    "type": "string",
    "maxLength": 239,
    "description": "The public list of receivers, offered after the code plug's own. Missing: the service's own (UberSDR's instances.ubersdr.org); empty: none."
   },
   "channels": {
    "type": "array",
    "description": "The app uses channels with a frequency and a demodulator, up to 100 channels of every mode together; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "required": [
     "frequency",
     "demod"
    ],
    "properties": {
     "frequency": {
      "type": "integer",
      "minimum": 0,
      "maximum": 30000000,
      "description": "Hz."
     },
     "demod": {
      "enum": [
       "usb",
       "lsb",
       "cwu",
       "cwl",
       "am"
      ],
      "description": "The demodulator: upper or lower sideband, CW on either side, or AM."
     },
     "bandwidth": {
      "type": "integer",
      "minimum": 1,
      "maximum": 20000,
      "description": "The filter's width, Hz: the demodulator's nearest (USB and LSB 1800 to 3000, CW 250 or 500, AM 6000 to 12000). Missing: the demodulator's own."
     },
     "span": {
      "type": "integer",
      "minimum": 5000,
      "maximum": 30000000,
      "description": "How wide the waterfall shows, Hz. Missing: as it was."
     }
    }
   }
  }
 },
 "urn:yealink-t48s:radio:ysf:1": {
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "urn:yealink-t48s:radio:ysf:1",
  "title": "RadioHead code plug, YSF section version 1",
  "description": "modes.ysf in a code plug of format version 2: System Fusion over a YSF reflector. A reflector is one room with no destinations, so there are no contacts: every call goes to ALL. Keys not described here are allowed and must be kept. See README.md beside this file.",
  "type": "object",
  "required": [
   "version"
  ],
  "properties": {
   "version": {
    "const": 1,
    "description": "This section's own version. A newer one is kept whole and not used."
   },
   "channels": {
    "type": "array",
    "description": "The app uses channels that go through a server (module ysf-net), up to 100 channels of every mode together; the rest are kept, and their numbers and ids stay taken.",
    "items": {
     "$ref": "#/$defs/channel"
    }
   }
  },
  "$defs": {
   "channel": {
    "allOf": [
     {
      "$ref": "urn:yealink-t48s:radio:codeplug:2#/$defs/channel_base"
     }
    ],
    "type": "object",
    "properties": {
     "dg_id": {
      "type": "integer",
      "minimum": 0,
      "maximum": 99,
      "default": 0,
      "description": "The DG-ID sent with each call. A plain YSF reflector ignores it; a DG-ID gateway uses it to choose where the call goes."
     }
    }
   }
  }
 }
};
})(typeof window !== 'undefined' ? window : globalThis);
