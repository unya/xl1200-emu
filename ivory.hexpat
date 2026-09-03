enum CdrCode_cdr : u8 {
    Next = 0,
    Illegal = 1,
    Normal = 2,
    Jump = 3
};

enum CdrCode_seq : u8 {
    Normal = 0,
    Fence = 1,
    Back = 2,
    NextWord = 3
};

union CdrCode {
    CdrCode_cdr cdr;
    CdrCode_seq seq;
};

enum ArrayElement : u8 {
    Fixnum = 0,
    Character = 1,
    Boole = 2,
    Object = 3,
};

enum types : u8 {
    Null = 0x00,
    MonitorForward,
    HeaderP,
    HeaderI,
    OneQForward,
    HeaderForward,
    ElementForward,
    
    Fixnum = 10,
    SmallRatio,
    SingleFloat,
    DoubleFloat,
    Bignum,
    BigRatio,
    Complex,
    SpareNumber,
    
    Instance = 20,
    ListInstance,
    ArrayInstance,
    StringInstance,
    
    NIL = 24,
    List,
    Array,
    String,
    Symbol = 30,
    Locative,
    LexicalClosure,
    DynamicClosure,
    CompiledFunction,
    GenericFunction,
    SparePointer1,
    SparePointer2,
    
    PhysicalAddress = 40,
    SpareImmediate1 = 41,
    SparePointer3,
    Character,
    SparePointer4,
    
    GCForward = 45,
    
    EvenPC = 46,
    OddPC = 47,
    
    CallCompiledEven = 50,
    CallCompiledOdd = 51,
    CallIndirect = 52,
    CallGeneric = 53,
    CallCompiledEvenPrefetch = 54,
    CallCompiledOddPrefetch = 55,
    IndirectPrefetch = 56,
    GenericPrefetch = 57,
    
    PackedInstruction = 66 ... 77
};

bitfield tag {
  CdrCode_cdr cdr_code:2;
  types type_code:6;
};

bitfield raw_word {
    unsigned data : 32;
    types type : 6;
    CdrCode_cdr cdr : 2;
};

bitfield PackedInstruction {
    u16 even : 16;
    u16 odd : 16;
    unsigned N : 3;
    unsigned S: 3;
    CdrCode_cdr : 2;
};

union ivory_word {
  raw_word raw;
};
ivory_word words[0x100] @ 0x00;