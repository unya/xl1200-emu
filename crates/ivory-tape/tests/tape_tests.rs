use std::fs::File;
use std::io::{BufReader, Cursor};
use std::path::Path;

use ivory_tape::{
    attribute::FileAttributeInfo,
    pathname::{NamingStyle, SymbolicsPathname},
    stream::{StreamVersion, TapeStreamReader},
    tape::{TapeArchive, TextMode},
};

#[test]
fn test_pathname_parsing() {
    let p = SymbolicsPathname::parse("SYS:SITE;NOTICE.TEXT.119");
    assert_eq!(p.host.as_deref(), Some("SYS"));
    assert_eq!(p.directories, vec!["SITE"]);
    assert_eq!(p.name, "NOTICE");
    assert_eq!(p.extension.as_deref(), Some("TEXT"));
    assert_eq!(p.version.as_deref(), Some("119"));

    assert_eq!(
        p.to_path(NamingStyle::Sct).to_str().unwrap(),
        "sys.sct/site/notice.text.~119~"
    );
    assert_eq!(
        p.to_path(NamingStyle::Unix).to_str().unwrap(),
        "sys/site/notice.text.~119~"
    );
    assert_eq!(
        p.to_path(NamingStyle::Clean).to_str().unwrap(),
        "site/notice.text"
    );
    assert_eq!(
        p.to_path(NamingStyle::Vms).to_str().unwrap(),
        "SYS/SITE/NOTICE.TEXT;119"
    );

    let p2 = SymbolicsPathname::parse("SYS:EMBEDDING;RPC;VLM;MAKEFILE..1");
    assert_eq!(p2.host.as_deref(), Some("SYS"));
    assert_eq!(p2.directories, vec!["EMBEDDING", "RPC", "VLM"]);
    assert_eq!(p2.name, "MAKEFILE");
    assert_eq!(p2.extension, None);
    assert_eq!(p2.version.as_deref(), Some("1"));
    assert_eq!(
        p2.to_path(NamingStyle::Sct).to_str().unwrap(),
        "sys.sct/embedding/rpc/vlm/makefile.~1~"
    );
}

#[test]
fn test_attribute_parsing() {
    let text = r#"#S(DIS:FILE-ATTRIBUTE-INFO-V-1 :OVERHEAD-ATTRIBUTES (:USER-ID "Reti" :DUMP-TIME 3116835844 :COMPRESSION :SYMBOLICS) :FILE-WRITER-ATTRIBUTES (:REEL-TITLE "Distribution for systems Legal Notice, et al" :ORIGINAL-PATHNAME #P"SYS:SITE;NOTICE.TEXT.119") :FILE-SYSTEM-ATTRIBUTES (:ELEMENT-TYPE CHARACTER :CREATION-DATE 3108888980 :AUTHOR "Reti" :LENGTH-IN-BYTES 5387))"#;

    let attr = FileAttributeInfo::parse(text);
    assert_eq!(attr.user_id.as_deref(), Some("Reti"));
    assert_eq!(attr.author.as_deref(), Some("Reti"));
    assert_eq!(attr.dump_time, Some(3116835844));
    assert_eq!(attr.creation_date, Some(3108888980));
    assert_eq!(attr.compression.as_deref(), Some("SYMBOLICS"));
    assert_eq!(attr.reel_title.as_deref(), Some("Distribution for systems Legal Notice, et al"));
    assert_eq!(attr.original_pathname.as_deref(), Some("SYS:SITE;NOTICE.TEXT.119"));
    assert_eq!(attr.element_type.as_deref(), Some("CHARACTER"));
    assert_eq!(attr.length_in_bytes, Some(5387));
    assert!(attr.is_character());
    assert!(attr.is_compressed());

    let sys_time = attr.creation_system_time().unwrap();
    let unix_secs = sys_time.duration_since(std::time::UNIX_EPOCH).unwrap().as_secs();
    // 3108888980 - 2208988800 = 899900180
    assert_eq!(unix_secs, 899900180);
}

#[test]
fn test_stream_reader_v1() {
    let mut stream_bytes = Vec::new();
    stream_bytes.extend_from_slice(b"EMBEDDED-LENGTH-STREAM VERSION 1\rEND\r");
    stream_bytes.extend_from_slice(b"FILE test.txt\r");
    stream_bytes.extend_from_slice(b"BLOK000000000005HELLO");
    stream_bytes.extend_from_slice(b"BLOK000000000006 WORLD");
    stream_bytes.extend_from_slice(b"EOF ");
    stream_bytes.extend_from_slice(b"EOV ");

    let mut reader = TapeStreamReader::new(Cursor::new(stream_bytes)).unwrap();
    assert_eq!(reader.version(), StreamVersion::Version1);

    let entry = reader.next_entry().unwrap().unwrap();
    assert_eq!(entry.name, "test.txt");
    assert_eq!(entry.data, b"HELLO WORLD");

    assert!(reader.next_entry().unwrap().is_none());
}

#[test]
fn test_stream_reader_v2() {
    let mut stream_bytes = Vec::new();
    stream_bytes.extend_from_slice(b"EMBEDDED-LENGTH-STREAM VERSION 2\nEND\n");
    stream_bytes.extend_from_slice(b"FILE v2test\n");
    // BLOK: 10 digits length + 10 digits backpointer
    stream_bytes.extend_from_slice(b"BLOK00000000050000000000HELLO");
    // EOF: 4 bytes + 20 bytes backpointers
    stream_bytes.extend_from_slice(b"EOF 00000000000000000000");
    stream_bytes.extend_from_slice(b"EOV ");

    let mut reader = TapeStreamReader::new(Cursor::new(stream_bytes)).unwrap();
    assert_eq!(reader.version(), StreamVersion::Version2);

    let entry = reader.next_entry().unwrap().unwrap();
    assert_eq!(entry.name, "v2test");
    assert_eq!(entry.data, b"HELLO");

    assert!(reader.next_entry().unwrap().is_none());
}

#[test]
fn test_notice_decompression_against_reference() {
    let tape_path = Path::new("og2/DISTRIBUTION/OG2_SOURCE_DIST.TAPE;1");
    let ref_path = Path::new("og2/NOTICE.TEXT;119");

    if !tape_path.exists() || !ref_path.exists() {
        eprintln!("Skipping integration test: tape or reference file not found");
        return;
    }

    let file = File::open(tape_path).unwrap();
    let reader = BufReader::new(file);
    let archive = TapeArchive::load(reader).unwrap();

    let notice_file = archive
        .files
        .iter()
        .find(|f| f.pathname == "SYS:SITE;NOTICE.TEXT.119")
        .expect("NOTICE.TEXT.119 not found on tape");

    let decompressed = notice_file.decompress(TextMode::Auto).unwrap();
    let reference_bytes = std::fs::read(ref_path).unwrap();

    assert_eq!(
        decompressed.len(),
        reference_bytes.len(),
        "Decompressed size mismatch"
    );
    assert_eq!(
        decompressed, reference_bytes,
        "Decompressed content does not match reference file exactly"
    );
}
