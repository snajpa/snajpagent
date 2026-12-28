// SPDX-License-Identifier: GPL-2.0-only
import Foundation

// Exercise the real pipe reader while the main queue can't present frames.
private let sent = DispatchSemaphore(value: 0)

func snag_vm_run(_ argc: Int32, _ argv: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?,
                 _ name: String, _ input: Int32, _ output: Int32) -> Int32 {
    let pipe = FileHandle(fileDescriptor: output)
    for i in 0..<1000 {
        let row = i % 8
        let frame = "[\"test\",[],[8,24,0,0,0,\"1\",[\(row),3,0,0,0,\"\(i)\"]]]\n"
        pipe.write(Data(frame.utf8))
    }
    sent.signal()
    return 0
}

@main struct CheckFrames {
    static func main() throws {
        let first = try Screen(Data(#"["w",[],[3,8,1,1,0,"1",[0,2,0,0,0,"Hi"],[1,1,0,0,0,"x"]]]"#.utf8), previous: nil)
        let erase = try Screen(Data(#"["w",[],[3,8,0,0,0,"1",[1]]]"#.utf8), previous: first)
        let last = try Screen(Data(#"["w",[],[3,8,0,0,0,"1",[2,3,65536,0,0,"key"]]]"#.utf8), previous: erase)
        precondition(first.rows[0] === last.rows[0] && first.rows[1] !== last.rows[1])
        precondition(first.text() == "Hi\nx\n" && last.text() == "Hi\n\n")
        precondition(last.text(1...1) == "i")
        let resized = try Screen(Data(#"["w",[],[3,4,0,0,0,"0"]]"#.utf8), previous: last)
        precondition(!resized.copy && resized.text() == "\n\n")

        let workspace = Workspace()
        var displayed = 0
        var latest: Screen?
        workspace.display = {
            displayed += 1
            latest = $0
            Thread.sleep(forTimeInterval: 0.005) // Simulate a busy UI thread.
        }
        workspace.stopped = { code in
            precondition(code == 0 && displayed > 0 && displayed < 1000)
            precondition(latest?.text() == (992...999).map(String.init).joined(separator: "\n"))
            print("1,000 deltas, \(displayed) presentations, all final rows retained")
            exit(0)
        }
        workspace.start(root: URL(fileURLWithPath: "/"), resume: nil)
        precondition(sent.wait(timeout: .now() + 10) == .success)
        DispatchQueue.main.asyncAfter(deadline: .now() + 10) { exit(1) }
        dispatchMain()
    }
}
