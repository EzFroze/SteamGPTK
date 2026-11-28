// Reads Steam's appinfo.vdf cache and prints key=value metadata for one app on
// stdout. Usage: appinfo <appinfo.vdf|appinfo folder> <appid>.
//
// common/icon is a 32x32 thumbnail. common/clienticon is the real multi-res
// icon, and the two hashes differ for most apps, so the icon cannot be
// inferred from the filesystem. Exits non-zero without printing on read
// failure.

import Foundation

let args = CommandLine.arguments

func sameBundle(_ left: String, _ right: String) throws -> Bool {
    let fm = FileManager.default
    let a = try fm.attributesOfItem(atPath: left)
    let b = try fm.attributesOfItem(atPath: right)
    guard let kind = a[.type] as? FileAttributeType,
          kind == b[.type] as? FileAttributeType else { return false }
    switch kind {
    case .typeSymbolicLink:
        return try fm.destinationOfSymbolicLink(atPath: left)
            == fm.destinationOfSymbolicLink(atPath: right)
    case .typeDirectory:
        let names = try fm.contentsOfDirectory(atPath: left)
        let other = try fm.contentsOfDirectory(atPath: right)
        // Bytes, not String: == treats NFC and NFD names as equal.
        guard Set(names.map { Array($0.utf8) }) == Set(other.map { Array($0.utf8) }) else { return false }
        for name in names {
            guard try sameBundle((left as NSString).appendingPathComponent(name),
                                 (right as NSString).appendingPathComponent(name)) else { return false }
        }
        return true
    case .typeRegular:
        guard (a[.posixPermissions] as? NSNumber) == (b[.posixPermissions] as? NSNumber) else { return false }
        return fm.contentsEqual(atPath: left, andPath: right)
    default:
        throw CocoaError(.fileReadUnknown)
    }
}

if args.count == 4, args[1] == "--same-bundle" {
    do {
        exit(try sameBundle(args[2], args[3]) ? 0 : 1)
    } catch {
        exit(2)
    }
}

guard args.count == 3, let wantAppID = UInt32(args[2]) else {
    fputs("usage: appinfo <appinfo.vdf|appinfo folder> <appid>\n", stderr)
    exit(2)
}

func cacheFiles(_ path: String) -> [String]? {
    var isDir: ObjCBool = false
    guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir) else { return nil }
    guard isDir.boolValue else { return [path] }
    guard let names = try? FileManager.default.contentsOfDirectory(atPath: path) else { return nil }
    let shards = names.filter { $0.hasPrefix("appinfo_") && $0.hasSuffix(".vdf") }.sorted()
    return shards.isEmpty ? nil : shards.map { (path as NSString).appendingPathComponent($0) }
}

enum VDFError: Error {
    case truncated
    case unknownType(UInt8)
    case unknownMagic(UInt32)
    case badStringIndex(UInt32)
    case excessiveNesting
}

indirect enum Value {
    case string(String)
    case number(Int64)
    case section([String: Value])
}

struct Cursor {
    let b: [UInt8]
    var p: Int
    let end: Int

    init(b: [UInt8], p: Int, end: Int? = nil) {
        self.b = b
        self.p = p
        self.end = end ?? b.count
    }

    mutating func u8() throws -> UInt8 {
        guard p < end else { throw VDFError.truncated }
        defer { p += 1 }
        return b[p]
    }

    mutating func u32() throws -> UInt32 {
        guard p + 4 <= end else { throw VDFError.truncated }
        defer { p += 4 }
        return UInt32(b[p]) | UInt32(b[p + 1]) << 8
            | UInt32(b[p + 2]) << 16 | UInt32(b[p + 3]) << 24
    }

    mutating func u64() throws -> UInt64 {
        var v: UInt64 = 0
        for i in 0..<8 {
            guard p + i < end else { throw VDFError.truncated }
            v |= UInt64(b[p + i]) << (8 * UInt64(i))
        }
        p += 8
        return v
    }

    // Values and, before the string table existed, keys are NUL terminated.
    mutating func cstring() throws -> String {
        var end = p
        while end < self.end && b[end] != 0 { end += 1 }
        guard end < self.end else { throw VDFError.truncated }
        let s = String(decoding: b[p..<end], as: UTF8.self)
        p = end + 1
        return s
    }

    // A wide string ends at a NUL pair, not a single NUL.
    mutating func wcstring() throws -> String {
        var end = p
        while end + 1 < self.end && !(b[end] == 0 && b[end + 1] == 0) { end += 2 }
        guard end + 1 < self.end else { throw VDFError.truncated }
        var units: [UInt16] = []
        var i = p
        while i < end {
            units.append(UInt16(b[i]) | UInt16(b[i + 1]) << 8)
            i += 2
        }
        p = end + 2
        return String(decoding: units, as: UTF16.self)
    }

    mutating func skip(_ n: Int) throws {
        guard p + n <= end else { throw VDFError.truncated }
        p += n
    }
}

// v29 moved every key into one table at the end of the file and left an index
// in its place, so the table has to be read before any app can be parsed.
func readStringTable(_ b: [UInt8], at offset: Int) throws -> [String] {
    var c = Cursor(b: b, p: offset)
    let count = try c.u32()
    var out: [String] = []
    guard count <= c.end - c.p else { throw VDFError.truncated }
    out.reserveCapacity(Int(count))
    for _ in 0..<count { out.append(try c.cstring()) }
    return out
}

func readSection(_ c: inout Cursor, _ table: [String]?, depth: Int = 0) throws -> [String: Value] {
    guard depth < 64 else { throw VDFError.excessiveNesting }
    var out: [String: Value] = [:]
    while true {
        let type = try c.u8()
        // 0x0b is the alternate section terminator the format also allows.
        if type == 0x08 || type == 0x0b { return out }
        let key: String
        if let table = table {
            let i = try c.u32()
            guard Int(i) < table.count else { throw VDFError.badStringIndex(i) }
            key = table[Int(i)]
        } else {
            key = try c.cstring()
        }
        switch type {
        // Handles every type the format defines. An unused-but-legal type inside
        // an app entry would otherwise drop the whole entry and its name.
        case 0x00: out[key] = .section(try readSection(&c, table, depth: depth + 1))
        case 0x01: out[key] = .string(try c.cstring())
        case 0x02: out[key] = .number(Int64(Int32(bitPattern: try c.u32())))
        case 0x03: try c.skip(4)
        case 0x04: try c.skip(4)
        case 0x05: out[key] = .string(try c.wcstring())
        case 0x06: try c.skip(4)
        case 0x07: out[key] = .number(Int64(bitPattern: try c.u64()))
        case 0x0a: out[key] = .number(Int64(bitPattern: try c.u64()))
        default: throw VDFError.unknownType(type)
        }
    }
}

// The beta cache has an index and a string table for each shard. Decode the
// table only when the requested app is present, and bound key data to its record.
func findShardApp(_ b: [UInt8], _ appID: UInt32) throws -> [String: Value]? {
    var header = Cursor(b: b, p: 16)
    let count = Int(try header.u32())
    let indexSize = Int(try header.u32())
    let stringCount = Int(try header.u32())
    let stringsSize = Int(try header.u32())
    let dataSize = Int(try header.u32())
    let indexStart = 0x2c
    let stringsStart = indexStart + indexSize
    let dataStart = stringsStart + stringsSize
    guard dataStart + dataSize == b.count, count <= indexSize / 16,
          stringCount <= stringsSize else { throw VDFError.truncated }

    var record = Cursor(b: b, p: indexStart, end: stringsStart)
    for _ in 0..<count {
        let id = try record.u32()
        let offset = Int(try record.u32())
        let size = Int(try record.u32())
        let extra = Int(try record.u32())
        try record.skip(extra)
        guard size >= 20, offset <= dataSize, size <= dataSize - offset else { throw VDFError.truncated }
        guard id == appID else { continue }
        var strings = Cursor(b: b, p: stringsStart, end: dataStart)
        let table = try (0..<stringCount).map { _ in try strings.cstring() }
        return try appKeys(b, start: dataStart + offset + 20, end: dataStart + offset + size, table: table)
    }
    guard record.p == stringsStart else { throw VDFError.truncated }
    return nil
}

func appKeys(_ b: [UInt8], start: Int, end: Int, table: [String]?) throws -> [String: Value] {
    var kv = Cursor(b: b, p: start, end: end)
    let root = try readSection(&kv, table)
    if case .section(let inner)? = root["appinfo"] { return inner }
    return root
}

func findApp(_ b: [UInt8], _ appID: UInt32) throws -> [String: Value]? {
    var head = Cursor(b: b, p: 0)
    let magic = try head.u32()
    if magic == 0x0756_442A { return try findShardApp(b, appID) }
    _ = try head.u32()

    var table: [String]? = nil
    var pos: Int
    var entriesEnd = b.count
    // The sha1 of the entry's own binary vdf arrived in v28, which moves the
    // start of the key data 20 bytes further into every app entry.
    var entryHeader = 60
    switch magic {
    case 0x0756_4429:
        let offset = try head.u64()
        guard offset >= 16, offset < UInt64(b.count) else { throw VDFError.truncated }
        table = try readStringTable(b, at: Int(offset))
        entriesEnd = Int(offset)
        pos = 16
    case 0x0756_4428:
        pos = 8
    case 0x0756_4427:
        pos = 8
        entryHeader = 40
    default:
        throw VDFError.unknownMagic(magic)
    }

    while pos + 4 <= entriesEnd {
        var e = Cursor(b: b, p: pos, end: entriesEnd)
        let id = try e.u32()
        if id == 0 { return nil }
        let size = Int(try e.u32())
        guard size >= entryHeader, size <= entriesEnd - pos - 8 else { throw VDFError.truncated }
        let entryEnd = pos + 8 + size
        let start = pos + 8 + entryHeader
        if id == appID { return try appKeys(b, start: start, end: entryEnd, table: table) }
        pos = entryEnd
    }
    throw VDFError.truncated
}

func findApp(in path: String, appID: UInt32) throws -> [String: Value]? {
    guard let files = cacheFiles(path) else { throw CocoaError(.fileReadNoSuchFile) }
    for file in files {
        let data = try Data(contentsOf: URL(fileURLWithPath: file), options: .mappedIfSafe)
        if let app = try findApp(Array(data), appID) { return app }
    }
    return nil
}

do {
    guard let app = try findApp(in: args[1], appID: wantAppID) else {
        fputs("appinfo: no entry for appid \(wantAppID)\n", stderr)
        exit(1)
    }
    guard case .section(let common)? = app["common"] else {
        fputs("appinfo: appid \(wantAppID) has no common section\n", stderr)
        exit(1)
    }
    // A newline in a value would break the key=value framing the caller reads.
    for key in ["name", "icon", "clienticon", "logo"] {
        guard case .string(let v)? = common[key], !v.isEmpty else { continue }
        let flat = v.replacingOccurrences(of: "\n", with: " ")
            .replacingOccurrences(of: "\r", with: " ")
        print("\(key)=\(flat)")
    }
} catch {
    fputs("appinfo: cannot parse \(args[1]): \(error)\n", stderr)
    exit(1)
}
