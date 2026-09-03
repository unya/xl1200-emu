# Symbolics FEP 3.30 Boot ROM Disassembly & Structural Documentation

- **Revision**: `IFEP promJ (115988-E / 115989-E)`
- **Total 40-Bit Words**: 26214 (131072 bytes)
- **Address Range**: `0o777400000` to `0o777577777`
- **Reset Vector**: `0o777400100`

## 1. ROM Header & Boot Dispatch Table (Words 0o000000 - 0o000100)

```text
0o0777400000: [0o05       Illegal] 0x49465020
0o0777400001: [0o57       Illegal] 0x70726d4a
0o0777400002: [Null       Next   ] 0x01000010
0o0777400003: [MonitorForward Next   ] 0x04f80000
0o0777400004: [MonitorForward Next   ] 0x004a0000
0o0777400005: [Null       Next   ] 0x08530000
0o0777400006: [Null       Next   ] 0x8810f86a
0o0777400007: [Null       Next   ] 0x61002000
0o0777400010: [HEADER-I Illegal] total_size=9770 suffix_size=20 (0x0050262a)
0o0777400011: [FIXNUM   Illegal] 0x2c2e303a (",.0:")
0o0777400012: [FIXNUM   Illegal] 0x41424344 ("ABCD")
0o0777400013: [FIXNUM   Illegal] 0x45464748 ("EFGH")
0o0777400014: [FIXNUM   Illegal] 0x494b4c4d ("IKLM")
0o0777400015: [FIXNUM   Illegal] 0x4e4f5052 ("NOPR")
0o0777400016: [FIXNUM   Illegal] 0x53545556 ("STUV")
0o0777400017: [FIXNUM   Illegal] 0x5758595a ("WXYZ")
0o0777400020: [FIXNUM   Illegal] 0x7e8da16c ("~..l")
0o0777400021: [FUNCTION Next   ] entry=0o0076041445 (0x00f84325)
0o0777400022: [FUNCTION Next   ] entry=0o0076042456 (0x00f8452e)
0o0777400023: [FUNCTION Next   ] entry=0o0076121432 (0x00f8a31a)
0o0777400024: [FUNCTION Next   ] entry=0o0076166036 (0x00f8ec1e)
0o0777400025: [FUNCTION Next   ] entry=0o0076013426 (0x00f81716)
0o0777400026: [FUNCTION Next   ] entry=0o0076030023 (0x00f83013)
0o0777400027: [FUNCTION Next   ] entry=0o0076177422 (0x00f8ff12)
0o0777400030: [FUNCTION Next   ] entry=0o0076003025 (0x00f80615)
0o0777400031: [FUNCTION Next   ] entry=0o0076153422 (0x00f8d712)
0o0777400032: [FUNCTION Next   ] entry=0o0076034056 (0x00f8382e)
0o0777400033: [FUNCTION Next   ] entry=0o0076011036 (0x00f8121e)
0o0777400034: [FUNCTION Next   ] entry=0o0076061053 (0x00f8622b)
0o0777400035: [FUNCTION Next   ] entry=0o0076061035 (0x00f8621d)
0o0777400036: [FUNCTION Next   ] entry=0o0076025456 (0x00f82b2e)
0o0777400037: [FUNCTION Next   ] entry=0o0076143032 (0x00f8c61a)
0o0777400040: [FUNCTION Next   ] entry=0o0076026442 (0x00f82d22)
0o0777400041: [FUNCTION Next   ] entry=0o0076062431 (0x00f86519)
0o0777400042: [FUNCTION Next   ] entry=0o0076127425 (0x00f8af15)
0o0777400043: [FUNCTION Next   ] entry=0o0076010025 (0x00f81015)
0o0777400044: [FUNCTION Next   ] entry=0o0076100431 (0x00f88119)
0o0777400045: [FUNCTION Next   ] entry=0o0076135424 (0x00f8bb14)
0o0777400046: [FUNCTION Next   ] entry=0o0076007027 (0x00f80e17)
0o0777400047: [FUNCTION Next   ] entry=0o0076121424 (0x00f8a314)
0o0777400050: [FUNCTION Next   ] entry=0o0076136426 (0x00f8bd16)
0o0777400051: [FUNCTION Next   ] entry=0o0076156023 (0x00f8dc13)
0o0777400052: [FUNCTION Next   ] entry=0o0076105434 (0x00f88b1c)
0o0777400053: [FUNCTION Next   ] entry=0o0076060023 (0x00f86013)
0o0777400054: [FUNCTION Next   ] entry=0o0076067552 (0x00f86f6a)
0o0777400055: [FUNCTION Next   ] entry=0o0076057060 (0x00f85e30)
0o0777400056: [FUNCTION Next   ] entry=0o0076137530 (0x00f8bf58)
0o0777400057: [FUNCTION Next   ] entry=0o0076173453 (0x00f8f72b)
0o0777400060: [FUNCTION Next   ] entry=0o0076054531 (0x00f85959)
0o0777400061: [FUNCTION Next   ] entry=0o0076111036 (0x00f8921e)
0o0777400062: [FUNCTION Illegal] entry=0o0076011400 (0x00f81300)
0o0777400063: [HEADER-I Illegal] total_size=19781 suffix_size=20 (0x00504d45)
0o0777400064: [FIXNUM   Illegal] 0x524c494e ("RLIN")
0o0777400065: [FIXNUM   Illegal] 0x2d564944 ("-VID")
0o0777400066: [FIXNUM   Illegal] 0x454f2d4d ("EO-M")
0o0777400067: [FIXNUM   Illegal] 0x454d4f52 ("EMOR")
0o0777400070: [FIXNUM   Illegal] 0x5900af15 ("Y...")
0o0777400071: [FUNCTION Next   ] entry=0o0076033424 (0x00f83714)
0o0777400072: [FUNCTION Next   ] entry=0o0076120554 (0x00f8a16c)
0o0777400073: [FUNCTION Next   ] entry=0o0076066053 (0x00f86c2b)
0o0777400074: [FUNCTION Next   ] entry=0o0076025456 (0x00f82b2e)
0o0777400075: [FUNCTION Next   ] entry=0o0076044035 (0x00f8481d)
0o0777400076: [FUNCTION Next   ] entry=0o0076042456 (0x00f8452e)
0o0777400077: [FUNCTION Next   ] entry=0o0076075034 (0x00f87a1c)
0o0777400100: [FUNCTION Next   ] entry=0o0076061053 (0x00f8622b)
```

## 2. Hardware Reset Entry Routine

Disassembly of the primary reset and initialization routine:

```text
0o0777425542: [PACKED Jump   ] Even: BranchTrueElseNoPopHW SP[-143] | Odd: EqualNumberHW        FP[0x32]
0o0777425543: [Symbol     Normal ] 0x18fc06c8
0o0777425544: [PACKED Jump   ] Even: BranchTrueElseNoPopHW SP[-191] | Odd: EqualNumberHW        FP[0x22]
0o0777425545: [Symbol     Normal ] 0x21fc2ee0
0o0777425546: [PACKED Jump   ] Even: LogicTailTestHW      LP[0x5a] | Odd: UnbindNHW            POP
0o0777425547: [CALL-IndirectPrefetch Normal ] target=0o0076001161 (0x00f80271)
0o0777425550: [PACKED Next   ] Even: EphemeralpHW         IMM[0x00] | Odd: BranchTrueAndNoPopHW SP[-159]
0o0777425551: [PACKED Next   ] Even: CarHW                LP[0x73] | Odd: BranchTrueExtraPopHW DEST[-160]
0o0777425552: [PACKED Next   ] Even: PushLexicalVarNHW    FP[0x5a] | Odd: SpareOpHW            IMM[0x00]
0o0777425553: [CALL-IndirectPrefetch Jump   ] target=0o0076017000 (0x00f81e00)
0o0777425554: [PACKED Next   ] Even: TagHW                IMM[0xf0] | Odd: Block0ReadHW         SP[-142]
0o0777425555: [PACKED Next   ] Even: TagHW                LP[0xf0] | Odd: UnbindNHW            SP[-191]
0o0777425556: [PACKED Jump   ] Even: ZeropHW              FP[0x5a] | Odd: UnbindNHW            SP[-191]
0o0777425557: [CALL-IndirectPrefetch Normal ] target=0o0076001161 (0x00f80271)
0o0777425560: [PACKED Next   ] Even: ZeropHW              FP[0x5a] | Odd: CharLdbHW            FP[0x70]
0o0777425561: [CALL-IndirectPrefetch Jump   ] target=0o0076017000 (0x00f81e00)
0o0777425562: [PACKED Next   ] Even: EphemeralpHW         IMM[0xf0] | Odd: Block0ReadHW         SP[-142]
0o0777425563: [PACKED Next   ] Even: EphemeralpHW         IMM[0x80] | Odd: PushLexicalVarNHW    FP[0x73]
0o0777425564: [PACKED Jump   ] Even: BranchTrueElseNoPopHW SP[-191] | Odd: LesspHW              SP[-31]
0o0777425565: [Symbol     Normal ] 0x21fc0ce0
0o0777425566: [PACKED Jump   ] Even: BranchTrueHW         SP[-152] | Odd: UnbindNHW            POP
0o0777425567: [CALL-IndirectPrefetch Normal ] target=0o0076026400 (0x00f82d00)
0o0777425570: [Character  Jump   ] 0x00000371
0o0777425571: [PACKED Next   ] Even: CdrHW                FP[0xe0] | Odd: PushLexicalVarNHW    FP[0x72]
0o0777425572: [PACKED Jump   ] Even: StartCallHW          FP[0x00] | Odd: SpareOpHW            FP[0x30]
0o0777425573: [Character  Normal ] 0x00001e00
0o0777425574: [PACKED Next   ] Even: LogicTailTestHW      LP[0x70] | Odd: Block3ReadAluHW      FP[0x70]
0o0777425575: [CALL-CallIndirect Jump   ] target=0o0076024401 (0x00f82901)
0o0777425576: [Symbol     Jump   ] 0x00fc0600
0o0777425577: [PACKED Jump   ] Even: PushLexicalVarNHW    LP[0x39] | Odd: PushLexicalVarNHW    LP[0x73]
0o0777425600: [List       Normal ] 0x00f80073
0o0777425601: [PACKED Next   ] Even: CarHW                LP[0x73] | Odd: Block1ReadHW         SP[-207]
0o0777425602: [PACKED Next   ] Even: CarHW                IMM[0x70] | Odd: PushHW               IMM[0x00]
0o0777425603: [PACKED Next   ] Even: EphemeralpHW         FP[0x00] | Odd: SetCdrCode2HW        FP[0x4c]
0o0777425604: [PACKED Next   ] Even: TypeMemberHW         SP[-60] | Odd: EqlHW                LP[0x44]
0o0777425605: [PACKED Next   ] Even: BranchFalseElseNoPopHW SP[-85] | Odd: PushLexicalVarNHW    LP[0x33]
0o0777425606: [PACKED Next   ] Even: CarHW                FP[0xa4] | Odd: PushHW               LP[0x43]
0o0777425607: [PACKED Next   ] Even: SpareOpHW            SP[-156] | Odd: MemoryReadHW         IMM[0x0a]
0o0777425610: [PACKED Next   ] Even: AddHW                FP[0x52] | Odd: MemoryReadHW         SP[-117]
0o0777425611: [PACKED Next   ] Even: CarHW                POP | Odd: PushHW               FP[0x92]
0o0777425612: [PACKED Next   ] Even: Block2WriteHW        FP[0xe0] | Odd: LocateLocalsHW       SP[-187]
0o0777425613: [PACKED Next   ] Even: EndpHW               SP[-7] | Odd: PushAddressSpRelativeHW FP[0x00]
0o0777425614: [PACKED Next   ] Even: EndpHW               FP[0xc0] | Odd: PushLexicalVarNHW    FP[0x3a]
0o0777425615: [PACKED Jump   ] Even: SpareOpHW            LP[0x65] | Odd: SpareOpHW            IMM[0x06]
0o0777425616: [CALL-CallIndirect Jump   ] target=0o0076021400 (0x00f82300)
0o0777425617: [Character  Jump   ] 0x00005cf0
0o0777425620: [PACKED Jump   ] Even: SpareOpHW            LP[0x65] | Odd: SpareOpHW            IMM[0x46]
0o0777425621: [CALL-IndirectPrefetch Jump   ] target=0o0076024000 (0x00f82800)
0o0777425622: [Character  Jump   ] 0x00000300
0o0777425623: [PACKED Next   ] Even: CarHW                POP | Odd: Block0ReadHW         IMM[0x70]
0o0777425624: [PACKED Next   ] Even: CarHW                LP[0x73] | Odd: PushHW               FP[0x43]
0o0777425625: [PACKED Next   ] Even: CarHW                IMM[0xf4] | Odd: PushAddressSpRelativeHW FP[0x00]
0o0777425626: [PACKED Next   ] Even: CarHW                LP[0x07] | Odd: PushAddressSpRelativeHW FP[0x00]
0o0777425627: [PACKED Next   ] Even: StartCallHW          SP[-123] | Odd: ReturnKludgeHW       SP[-63]
0o0777425630: [PACKED Next   ] Even: EphemeralpHW         LP[0xf0] | Odd: BranchFalseElseExtraPopHW LP[0x20]
0o0777425631: [PACKED Next   ] Even: EndpHW               FP[0xe0] | Odd: TakeValuesHW         FP[0x40]
0o0777425632: [PACKED Jump   ] Even: SpareOpHW            LP[0x65] | Odd: SpareOpHW            IMM[0x06]
0o0777425633: [CALL-IndirectPrefetch Jump   ] target=0o0076020000 (0x00f82000)
0o0777425634: [Character  Jump   ] 0x00000300
0o0777425635: [PACKED Next   ] Even: ZeropHW              SP[-239] | Odd: Block0ReadHW         IMM[0x70]
0o0777425636: [0o04       Jump   ] 0x00f80022
0o0777425637: [PACKED Next   ] Even: CarHW                IMM[0x00] | Odd: BindLocativeHW       POP
0o0777425640: [PACKED Next   ] Even: CdrHW                LP[0x00] | Odd: PushNNilsHW          FP[0x40]
0o0777425641: [PACKED Next   ] Even: CdrHW                IMM[0x00] | Odd: PushNNilsHW          SP[-191]
```
