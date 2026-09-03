# Symbolics FEP 3.20 Boot ROM Disassembly & Structural Documentation

- **Revision**: `IFEP prom> (115988-B / 115989-B)`
- **Total 40-Bit Words**: 26214 (131072 bytes)
- **Address Range**: `0o777400000` to `0o777577777`
- **Reset Vector**: `0o777400100`

## 1. ROM Header & Boot Dispatch Table (Words 0o000000 - 0o000100)

```text
0o0777400000: [0o05       Illegal] 0x49465020
0o0777400001: [0o57       Illegal] 0x70726d3e
0o0777400002: [Null       Next   ] 0x01000010
0o0777400003: [MonitorForward Next   ] 0x04f80000
0o0777400004: [MonitorForward Next   ] 0x003e0000
0o0777400005: [Null       Next   ] 0x08470000
0o0777400006: [Null       Next   ] 0x8810f86e
0o0777400007: [Null       Next   ] 0x6000256f
0o0777400010: [FUNCTION Next   ] entry=0o0076105061 (0x00f88a31)
0o0777400011: [FUNCTION Next   ] entry=0o0076064435 (0x00f8691d)
0o0777400012: [FUNCTION Next   ] entry=0o0076031425 (0x00f83315)
0o0777400013: [FUNCTION Next   ] entry=0o0076022431 (0x00f82519)
0o0777400014: [FUNCTION Next   ] entry=0o0076033023 (0x00f83613)
0o0777400015: [FUNCTION Next   ] entry=0o0076134022 (0x00f8b812)
0o0777400016: [FUNCTION Next   ] entry=0o0076106422 (0x00f88d12)
0o0777400017: [FUNCTION Next   ] entry=0o0076116422 (0x00f89d12)
0o0777400020: [FUNCTION Next   ] entry=0o0076070422 (0x00f87112)
0o0777400021: [FUNCTION Illegal] entry=0o0076011400 (0x00f81300)
0o0777400022: [HEADER-I Illegal] total_size=19781 suffix_size=20 (0x00504d45)
0o0777400023: [FIXNUM   Illegal] 0x524c494e ("RLIN")
0o0777400024: [FIXNUM   Illegal] 0x2d564944 ("-VID")
0o0777400025: [FIXNUM   Illegal] 0x454f2d4d ("EO-M")
0o0777400026: [FIXNUM   Illegal] 0x454d4f52 ("EMOR")
0o0777400027: [FIXNUM   Illegal] 0x59007c31 ("Y.|1")
0o0777400030: [FUNCTION Next   ] entry=0o0076100033 (0x00f8801b)
0o0777400031: [FUNCTION Next   ] entry=0o0076075432 (0x00f87b1a)
0o0777400032: [FUNCTION Next   ] entry=0o0076112025 (0x00f89415)
0o0777400033: [FUNCTION Next   ] entry=0o0076017026 (0x00f81e16)
0o0777400034: [FUNCTION Next   ] entry=0o0076057425 (0x00f85f15)
0o0777400035: [FUNCTION Next   ] entry=0o0076012433 (0x00f8151b)
0o0777400036: [FUNCTION Next   ] entry=0o0076053025 (0x00f85615)
0o0777400037: [FUNCTION Next   ] entry=0o0076036425 (0x00f83d15)
0o0777400040: [FUNCTION Next   ] entry=0o0076102022 (0x00f88412)
0o0777400041: [FUNCTION Illegal] entry=0o0076006000 (0x00f80c00)
0o0777400042: [HEADER-I Illegal] total_size=22089 suffix_size=20 (0x00505649)
0o0777400043: [FIXNUM   Illegal] 0x44454f2d ("DEO-")
0o0777400044: [FIXNUM   Illegal] 0x4d454d4f ("MEMO")
0o0777400045: [FIXNUM   Illegal] 0x5259256f ("RY%o")
0o0777400046: [FUNCTION Next   ] entry=0o0076144461 (0x00f8c931)
0o0777400047: [FUNCTION Next   ] entry=0o0076016051 (0x00f81c29)
0o0777400050: [FUNCTION Next   ] entry=0o0076021433 (0x00f8231b)
0o0777400051: [FUNCTION Next   ] entry=0o0076007056 (0x00f80e2e)
0o0777400052: [FUNCTION Next   ] entry=0o0076104432 (0x00f8891a)
0o0777400053: [FUNCTION Next   ] entry=0o0076135461 (0x00f8bb31)
0o0777400054: [FUNCTION Next   ] entry=0o0076037031 (0x00f83e19)
0o0777400055: [FUNCTION Next   ] entry=0o0076120443 (0x00f8a123)
0o0777400056: [FUNCTION Next   ] entry=0o0076026026 (0x00f82c16)
0o0777400057: [FUNCTION Next   ] entry=0o0076125027 (0x00f8aa17)
0o0777400060: [FUNCTION Next   ] entry=0o0076045425 (0x00f84b15)
0o0777400061: [FUNCTION Next   ] entry=0o0076030031 (0x00f83019)
0o0777400062: [FUNCTION Next   ] entry=0o0076143022 (0x00f8c612)
0o0777400063: [FUNCTION Next   ] entry=0o0076062032 (0x00f8641a)
0o0777400064: [FUNCTION Next   ] entry=0o0076125422 (0x00f8ab12)
0o0777400065: [FUNCTION Illegal] entry=0o0076003000 (0x00f80600)
0o0777400066: [HEADER-I Illegal] total_size=21315 suffix_size=20 (0x00505343)
0o0777400067: [FIXNUM   Illegal] 0x5245454e ("REEN")
0o0777400070: [FIXNUM   Illegal] 0x00006270 ("..bp")
0o0777400071: [FUNCTION Next   ] entry=0o0076117034 (0x00f89e1c)
0o0777400072: [FUNCTION Next   ] entry=0o0076141552 (0x00f8c36a)
0o0777400073: [FUNCTION Next   ] entry=0o0076041034 (0x00f8421c)
0o0777400074: [FUNCTION Next   ] entry=0o0076022557 (0x00f8256f)
0o0777400075: [FUNCTION Next   ] entry=0o0076027033 (0x00f82e1b)
0o0777400076: [FUNCTION Next   ] entry=0o0076106031 (0x00f88c19)
0o0777400077: [FUNCTION Next   ] entry=0o0076020423 (0x00f82113)
0o0777400100: [FUNCTION Illegal] entry=0o0076004400 (0x00f80900)
```

## 2. Hardware Reset Entry Routine

Disassembly of the primary reset and initialization routine:

```text
0o0777400761: [PACKED Jump   ] Even: PushGlobalLogicVariableHW IMM[0x12] | Odd: CarHW                IMM[0x40]
0o0777400762: [CALL-IndirectPrefetch Jump   ] target=0o0076001000 (0x00f80200)
0o0777400763: [PACKED Next   ] Even: CarHW                POP | Odd: Block0ReadHW         SP[-143]
0o0777400764: [PACKED Next   ] Even: CarHW                FP[0xc0] | Odd: SubHW                LP[0x6b]
0o0777400765: [FIXNUM   Jump   ] 0x00000062 ("...b")
0o0777400766: [PACKED Next   ] Even: EndpHW               FP[0x5f] | Odd: PushHW               FP[0xb8]
0o0777400767: [PACKED Next   ] Even: BranchFalseAndNoPopElseNoPopExtraPopHW DEST[-197] | Odd: Block0ReadAluHW      FP[0xe0]
0o0777400770: [PACKED Next   ] Even: CarHW                POP | Odd: PushHW               IMM[0x80]
0o0777400771: [PACKED Next   ] Even: CarHW                FP[0xc0] | Odd: SubHW                LP[0x6b]
0o0777400772: [FIXNUM   Jump   ] 0x00000062 ("...b")
0o0777400773: [PACKED Next   ] Even: BranchFalseAndNoPopElseNoPopExtraPopHW DEST[-122] | Odd: SpareOpHW            FP[0xa8]
0o0777400774: [PACKED Next   ] Even: Block3WriteHW        SP[-237] | Odd: PushHW               FP[0xf6]
0o0777400775: [List       Illegal] 0x00f8f47b
0o0777400776: [Symbol     Next   ] 0x00f8df76
0o0777400777: [Symbol     Next   ] 0x00f8e87e
0o0777401000: [Symbol     Illegal] 0x00f87e12
0o0777401001: [List       Illegal] 0x00f80500
0o0777401002: [HEADER-I Next   ] total_size=33810 suffix_size=256 (0x04008412)
0o0777401003: [FUNCTION Illegal] entry=0o0076001774 (0x00f803fc)
0o0777401004: [PACKED Jump   ] Even: StartCallHW          FP[0x36] | Odd: CarHW                IMM[0x40]
0o0777401005: [PACKED Jump   ] Even: PopHW                LP[0x12] | Odd: SpareOpHW            IMM[0x46]
0o0777401006: [List       Illegal] 0x00f8f47b
0o0777401007: [Symbol     Next   ] 0x00f86e76
0o0777401010: [Symbol     Next   ] 0x00f8027b
0o0777401011: [Symbol     Illegal] 0x00f88712
0o0777401012: [List       Illegal] 0x00f80f00
0o0777401013: [HEADER-I Next   ] total_size=36114 suffix_size=256 (0x04008d12)
0o0777401014: [FUNCTION Illegal] entry=0o0076001774 (0x00f803fc)
0o0777401015: [PACKED Jump   ] Even: CarHW                POP | Odd: CarHW                IMM[0x40]
0o0777401016: [PACKED Next   ] Even: CarHW                FP[0xc0] | Odd: SubHW                LP[0x6b]
0o0777401017: [FIXNUM   Jump   ] 0x00000062 ("...b")
0o0777401020: [PACKED Next   ] Even: EndpHW               FP[0x5f] | Odd: PushHW               FP[0xb8]
0o0777401021: [PACKED Next   ] Even: CarHW                LP[0xc3] | Odd: SpareOpHW            IMM[0xe0]
0o0777401022: [PACKED Next   ] Even: CarHW                POP | Odd: BranchTrueExtraPopHW FP[0xa0]
0o0777401023: [PACKED Next   ] Even: CarHW                FP[0x40] | Odd: SubHW                LP[0x6b]
0o0777401024: [FIXNUM   Jump   ] 0x00000062 ("...b")
0o0777401025: [PACKED Next   ] Even: EndpHW               FP[0x5f] | Odd: PushHW               FP[0xb8]
0o0777401026: [PACKED Next   ] Even: CarHW                FP[0x72] | Odd: LdbHW                FP[0xe1]
0o0777401027: [PACKED Next   ] Even: Aset1HW              FP[0x36] | Odd: BranchFalseAndNoPopHW DEST[-221]
0o0777401030: [PACKED Next   ] Even: TypeMemberHW         SP[-237] | Odd: PushInstanceVariableHW FP[0x76]
0o0777401031: [List       Illegal] 0x00f86676
0o0777401032: [Symbol     Illegal] 0x00f80a00
0o0777401033: [HEADER-I Next   ] total_size=40210 suffix_size=256 (0x04009d12)
0o0777401034: [FUNCTION Illegal] entry=0o0076001770 (0x00f803f8)
0o0777401035: [PACKED Jump   ] Even: CarHW                LP[0x73] | Odd: CarHW                IMM[0x40]
0o0777401036: [PACKED Jump   ] Even: CatchOpenHW          SP[-146] | Odd: SpareOpHW            IMM[0x06]
0o0777401037: [CALL-CallIndirect Jump   ] target=0o0076116022 (0x00f89c12)
0o0777401040: [0o04       Jump   ] 0x00f80200
0o0777401041: [PACKED Next   ] Even: CarHW                POP | Odd: AddHW                FP[0x6b]
0o0777401042: [PACKED Next   ] Even: CdrHW                LP[0x76] | Odd: PushHW               FP[0x41]
0o0777401043: [PACKED Jump   ] Even: SpareOpHW            SP[-237] | Odd: SpareOpHW            IMM[0x46]
0o0777401044: [List       Illegal] 0x00f8f47b
0o0777401045: [Symbol     Next   ] 0x00f85877
0o0777401046: [Symbol     Next   ] 0x00f8107b
0o0777401047: [Symbol     Illegal] 0x00f8a512
0o0777401050: [List       Illegal] 0x00f80c00
0o0777401051: [HEADER-I Next   ] total_size=43794 suffix_size=256 (0x0400ab12)
0o0777401052: [FUNCTION Illegal] entry=0o0076001774 (0x00f803fc)
0o0777401053: [PACKED Jump   ] Even: TypeMemberHW         FP[0x12] | Odd: CarHW                IMM[0x40]
0o0777401054: [CALL-IndirectPrefetch Jump   ] target=0o0076001000 (0x00f80200)
0o0777401055: [PACKED Next   ] Even: CarHW                SP[-143] | Odd: AddHW                LP[0x6b]
0o0777401056: [PACKED Jump   ] Even: MovemInstanceVariableOrderedHW LP[0x5b] | Odd: SpareOpHW            IMM[0x46]
0o0777401057: [CALL-IndirectPrefetch Jump   ] target=0o0076100032 (0x00f8801a)
0o0777401060: [FIXNUM   Jump   ] 0x06000270 ("...p")
```
