// Read the base64 Sparkle seed from a pipe. Only the public key goes to disk.
import CryptoKit
import Foundation

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(1)
}

guard CommandLine.arguments.count == 2 else {
    fail("Usage: swift sparkle_public_key.swift <public-key-file>")
}
let input = FileHandle.standardInput.readDataToEndOfFile()
guard let encoded = String(data: input, encoding: .utf8),
      let seed = Data(base64Encoded: encoded.trimmingCharacters(in: .whitespacesAndNewlines)),
      seed.count == 32,
      let key = try? Curve25519.Signing.PrivateKey(rawRepresentation: seed) else {
    fail("Expected a base64-encoded 32-byte Nodehammer Sparkle key from 1Password.")
}
let output = URL(fileURLWithPath: CommandLine.arguments[1])
let publicKey = Data((key.publicKey.rawRepresentation.base64EncodedString() + "\n").utf8)
if FileManager.default.fileExists(atPath: output.path) {
    guard (try? Data(contentsOf: output)) == publicKey else {
        fail("Key mismatch. Refusing to replace the existing Sparkle public key.")
    }
    print("Verified \(output.path)")
} else {
    do {
        try publicKey.write(to: output, options: .withoutOverwriting)
    } catch {
        fail("Could not write \(output.path): \(error.localizedDescription)")
    }
    print("Saved \(output.path)")
}
