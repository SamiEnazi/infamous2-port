"""ps3tool's PSN license lookup (GitHub #40, #173, #175): every .rap that may be the license is tried, and the one
whose key decrypts the SELF is used.

The SELFs here are made by this test: a tiny NPDRM SELF whose metadata is encrypted, with ps3tool's own AES and the
public NPDRM keys it embeds, under the key a made-up .rap gives. So this checks the lookup, the ranking and the
try-each-key loop on real AES, not that a real game's license works (that needs a real PSN copy).

    python tests/test_ps3tool_rap.py
"""
import os
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import ps3tool  # noqa: E402

CID = 'EP9000-NPEA00318_00-TRIALSHP06021747'
KEY_REV = 0x0010
PAYLOAD = struct.pack('>II', 0x10008, 0x10010) + b'\x60\x00\x00\x00' * 62   # entry descriptor, then PPC nops


def cbc_encrypt(key, iv, data):
    out, prev = bytearray(), iv
    for i in range(0, len(data), 16):
        blk = ps3tool.ecb_encrypt(key, bytes(a ^ b for a, b in zip(data[i:i + 16], prev)))
        out += blk
        prev = blk
    return bytes(out)


def make_self(klic, lic=2, cid=CID):
    """A minimal NPDRM SELF (one PT_LOAD segment) whose metadata needs klic to decrypt."""
    keys = ps3tool.Keys()
    erk, riv = keys.self_key('NPDRM', KEY_REV)
    app_off, elf_off, phdr_off, ctrl_off = 0x70, 0x90, 0xD0, 0x108
    npd = b'NPD\0' + struct.pack('>III', 3, lic, 1) + cid.encode().ljust(0x30, b'\0') + bytes(0x40)
    ctrl = struct.pack('>IIQ', 3, 0x10 + len(npd), 0) + npd
    meta_off = ctrl_off + len(ctrl) - 0x20 + 0x18          # (metadata info at 0x20 + meta_off)
    info_off = 0x20 + meta_off
    nsec, nkeys = 1, 2
    hdrs_len = 0x20 + nsec * 0x30 + nkeys * 0x10
    header_len = info_off + 0x40 + hdrs_len
    data_off = (header_len + 0xF) & ~0xF
    vaddr = 0x10000

    mkey, miv = bytes(range(16)), bytes(range(16, 32))
    skey, siv = bytes(range(32, 48)), bytes(range(48, 64))
    hdrs = struct.pack(">QIIII", 0, 0, nsec, nkeys, 0) + bytes(8)
    hdrs += struct.pack('>QQIIIIIIII', data_off, len(PAYLOAD), 2, 0, 0, 0, 3, 0, 1, 1)
    hdrs += skey + siv
    assert len(hdrs) == hdrs_len
    info = mkey + bytes(16) + miv + bytes(16)
    info = cbc_encrypt(erk, riv, info)
    if klic is not None:
        info = cbc_encrypt(ps3tool.ecb_decrypt(keys.get('np_klic_key', 16), klic), bytes(16), info)

    eh = bytearray(0x40)
    eh[0:7] = b'\x7fELF\x02\x02\x01'
    struct.pack_into('>HHI', eh, 0x10, 2, 0x15, 1)
    struct.pack_into('>QQQ', eh, 0x18, vaddr, 0x40, 0)
    struct.pack_into('>HHHH', eh, 0x36, 0x38, 1, 0x40, 0)
    ph = struct.pack('>IIQQQQQQ', 1, 5, 0x100, vaddr, vaddr, len(PAYLOAD), len(PAYLOAD), 0x10000)

    d = bytearray(data_off + len(PAYLOAD))
    struct.pack_into('>4sIHHIQQ', d, 0, b'SCE\0', 2, KEY_REV, 1, meta_off, header_len, len(PAYLOAD))
    struct.pack_into('>10Q', d, 0x20, 3, app_off, elf_off, phdr_off, 0, 0, 0, ctrl_off, len(ctrl), 0)
    struct.pack_into('>QIIQ', d, app_off, 0x1010000001000003, 0x01000002, 8, 0x0001000300000000)
    d[elf_off:elf_off + 0x40] = eh
    d[phdr_off:phdr_off + 0x38] = ph
    d[ctrl_off:ctrl_off + len(ctrl)] = ctrl
    d[info_off:info_off + 0x40] = info
    d[info_off + 0x40:header_len] = ps3tool.ctr_crypt(mkey, miv, hdrs)
    d[data_off:] = ps3tool.ctr_crypt(skey, siv, PAYLOAD)
    return bytes(d)


def rap_for_test(seed):
    return bytes((seed * 37 + i * 11) & 0xFF for i in range(16))


class RapLookup(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        self.game = os.path.join(t, 'eboot')
        self.exdata = os.path.join(t, 'rpcs3', 'dev_hdd0', 'home', '00000001', 'exdata')
        self.mine = os.path.join(t, 'downloads')
        for d in (self.game, self.exdata, self.mine):
            os.makedirs(d)
        # keep the real PC's RPCS3 folders out of it
        self.env = {k: os.environ.get(k) for k in ('PS3_RAP_DIR', 'PS3_RPCS3_DIR', 'APPDATA', 'HOME', 'USERPROFILE')}
        for k in self.env:
            os.environ.pop(k, None)
        os.environ['HOME'] = os.environ['USERPROFILE'] = os.environ['APPDATA'] = os.path.join(t, 'nohome')
        self.keys = ps3tool.Keys()
        self.rap_key = self.keys.get('rap_key', 16)

    def tearDown(self):
        for k, v in self.env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        self.tmp.cleanup()

    def put(self, folder, name, data):
        p = os.path.join(folder, name)
        with open(p, 'wb') as f:
            f.write(data)
        return p

    def eboot(self, rap_seed, lic=2):
        klic = None if rap_seed is None else ps3tool.rap_to_rif(rap_for_test(rap_seed), self.rap_key)
        if lic == 3:
            klic = self.keys.get('np_klic_free', 16)
        return self.put(self.game, 'EBOOT_upd104.BIN', make_self(klic, lic))

    def decrypt(self, src, rap_files=()):
        out = os.path.join(self.game, 'EBOOT_upd104.elf')
        ps3tool.decrypt_self(src, out, self.keys, rap_files)
        with open(out, 'rb') as f:
            elf = f.read()
        self.assertEqual(elf[0x100:0x100 + len(PAYLOAD)], PAYLOAD)
        return elf

    def test_license_under_another_title_id_is_found_in_rpcs3(self):
        # the #175 case if the key were shared: RPCS3 holds the NPEA00319 file (the right key) and a wrong file
        # named exactly for NPEA00318; the NPEA00319 one is used
        src = self.eboot(1)
        self.put(self.exdata, CID + '.rap', rap_for_test(2))
        right = self.put(self.exdata, 'EP9000-NPEA00319_00-TRIALSHP06021747.rap', rap_for_test(1))
        os.environ['PS3_RPCS3_DIR'] = os.path.join(self.tmp.name, 'rpcs3')
        with open(src, 'rb') as f:
            s = ps3tool.Self(f.read(), src)
        s.to_elf(self.keys)
        self.assertEqual(os.path.normcase(s.license_used), os.path.normcase(right))
        self.decrypt(src)

    def test_given_rap_with_any_name(self):
        src = self.eboot(3)
        given = self.put(self.mine, 'my license (1).rap', rap_for_test(3))
        self.decrypt(src, [given])

    def test_several_dirs_in_ps3_rap_dir(self):
        src = self.eboot(4)
        self.put(self.exdata, 'EP9000-BCET70031_00-BETASHIP03311920.rap', rap_for_test(5))
        self.put(self.mine, 'EP9000-NPEA00318_00-SOMETHINGELSE00.rap', rap_for_test(4))
        os.environ['PS3_RAP_DIR'] = os.pathsep.join([self.exdata, self.mine])
        self.decrypt(src)

    def test_no_license_says_which_file_and_where(self):
        src = self.eboot(6)
        with self.assertRaises(ps3tool.Ps3ToolError) as e:
            self.decrypt(src)
        m = str(e.exception)
        self.assertIn(CID + '.rap', m)
        self.assertIn('no .rap was found', m)
        self.assertIn('exdata', m)

    def test_wrong_licenses_only(self):
        src = self.eboot(7)
        self.put(self.game, CID + '.rap', rap_for_test(8))
        given = self.put(self.mine, 'EP9000-BCET70031_00-BETASHIP03311920.rap', rap_for_test(9))
        with self.assertRaises(ps3tool.Ps3ToolError) as e:
            self.decrypt(src, [given])
        m = str(e.exception)
        self.assertIn('no license file tried unlocks', m)
        self.assertIn('tried 2:', m)
        self.assertIn(CID + '.rap', m)
        self.assertFalse(os.path.exists(os.path.join(self.game, 'EBOOT_upd104.elf')))

    def test_free_license_needs_no_rap(self):
        src = self.eboot(None, lic=3)
        self.decrypt(src)

    def test_ranking(self):
        a = self.put(self.exdata, 'zz-other-game.rap', rap_for_test(10))
        b = self.put(self.exdata, 'EP9000-NPEA00318_00-OTHERLABEL00000.rap', rap_for_test(11))
        c = self.put(self.exdata, 'EP9000-NPEA00319_00-TRIALSHP06021747.rap', rap_for_test(12))
        d = self.put(self.exdata, CID + '.rap', rap_for_test(13))
        self.put(self.exdata, 'copy-of-exact.rap', rap_for_test(13))      # same key twice: tried once
        self.put(self.exdata, 'broken.rap', b'not sixteen bytes long')     # not a .rap: skipped
        self.put(self.exdata, 'notes.txt', rap_for_test(14))
        g = self.put(self.mine, 'given.rap', rap_for_test(15))
        got = [p for p, _r in ps3tool.rap_candidates(os.path.join(self.game, 'EBOOT.BIN'), CID, [g], [self.exdata])]
        self.assertEqual([os.path.basename(p) for p in got],
                         [os.path.basename(x) for x in (g, d, c, b, a)])


if __name__ == '__main__':
    unittest.main(verbosity=2)
