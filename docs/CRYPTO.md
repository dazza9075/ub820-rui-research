# RUI JavaScript encryption (DP-UB820 / A8640EU)

The resident UI is a WebKit+V8 app rendered by the `AjaxCeplay` engine binary. Its JavaScript
modules under `/dtvrec/data/rui/ace001/{jslib,bdav,...}` come in two forms:
- `*.js`      — the source, **AES-encrypted** (high entropy).
- `*.js.cache`— pre-compiled engine bytecode, magic **`0xDEAD0007`** (NOT encrypted, but packed;
  string/identifier tables are UTF-16, readable with `strings -e l`).

## The cipher

- **AES-128-CBC, IV = 16 zero bytes, no padding.**
- Implemented with stock OpenSSL (`libcrypto.so.1.0.0`) in the normal world (NOT the TEE).
- A native JS class **`CipherKey`** with method **`setKey(key16)`** (both found via Ghidra:
  class-name + method-name strings next to a `JS_InitClass`-style registration) hands the engine
  the key; the engine then `EVP_DecryptInit`s with `EVP_aes_128_ecb`/`cbc` and decrypts the module.
- **Keys are per-module but drawn as 16-byte windows from a key stream** — they overlap, so a
  modest set of captured windows decrypts many files.

## Why you must *trigger* a decrypt

At runtime the engine loads the pre-built `*.js.cache`, so it **never decrypts `.js`** during normal
use (keys are only used at factory cache-build). Two ways to force it on your own device:
- **Delete the `*.js.cache`** (that have a `.js` sibling) in a custom firmware → the engine must
  decrypt the `.js` to rebuild the cache on load.
- Then **hook OpenSSL** (`LD_PRELOAD` on `EVP_DecryptInit`/`EVP_DecryptInit_ex`) inside `AjaxCeplay`
  and log key+iv as each module loads. Navigate menus/apps/disc to load every module.

## Decrypt

`scripts/decrypt-rui.sh <file.js> <keyhex>` (or `python3 scripts/ruicrypt.py dec|enc <keyhex> <in> <out>`).
Try each captured key against each file; the one that yields clean JS is the match.

The cipher is AES-128-CBC with a zero IV over the full 16-byte blocks. The last partial block (< 16 bytes) is a
CFB-style tail: it is XORed with AES-ECB(key, the last full ciphertext block). A plain
`openssl enc -d -aes-128-cbc -nopad` only handles the full blocks, so it silently drops each module's last few bytes.
`ruicrypt.py` handles the tail, and decrypt then re-encrypt is byte-identical, so edited modules can be re-encrypted
for the stock engine.

## Notes

- There's a second, unrelated crypto subsystem for auth/config params: `EVP_BytesToKey`
  (password-derived, CBC) with constant passphrases. Different code path, not the module key.
- The DRM keys (PlayReady/Widevine/AACS) are out of scope. Correction (2026-12-04): we used to say they live in the
  TrustZone secure world. Mapping the firmware showed most disc and DRM key handling (AACS/AACS2, BD+, CSS, the
  Widevine keybox, PlayReady's model key, HDCP session keys) is driver code in Panasonic's closed kernel driving a
  hardware security engine (HSC). OP-TEE is used only for Widevine and a boot-time setup call. Where the HSC keeps
  its root keys is not known, and we don't go looking.

## Static key derivation (alternative to runtime capture)

The per-`.js` key does **not** have to be captured at runtime — it is a deterministic function of the
**filename**, computable offline from the engine binary alone (verified against runtime-captured keys):

```text
basename = filename after the last '/'
index    = ( XOR of the five big-endian 32-bit words of SHA1(basename) ) % 9
key      = KEY_TABLE[index]     # 16 bytes; AES-128-CBC, IV=0 (+ CFB tail, see above)
```

`KEY_TABLE` is 9 × 16 bytes of `.rodata` in the engine binary (`AjaxCeplay`), located via the three
functions that implement this: one does `strrchr(path,'/')` → basename, calls the SHA1 helper, and
indexes the table; another feeds the result to an `EVP_*` AES decrypt with a zero IV. (Extract the table
from **your own** device's binary — it is key material and is not included here.) All nine slots are real keys.
(An earlier version of this page called the last slot a dud; that was wrong. `libjs2.js` hashes to it, and it
decrypts and re-encrypts byte-identically with that slot's key. Corrected 2026-12-04.)

Practical upshot: on hardware you own you can recover the whole key set from the binary without any
runtime hooking, and — because the key depends only on the name — you can encrypt a **new** `.js` such
that the stock engine will decrypt it (compute its index from its filename, encrypt with that key).
