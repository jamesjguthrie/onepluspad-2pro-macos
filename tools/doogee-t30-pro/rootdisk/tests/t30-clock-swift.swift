// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30-clock-swift: how long Swift concurrency's sleeps last here. Swift converts a deadline to Mach ticks as ns * 3 / 125
// (Apple's 24 MHz), so on another timebase Task.sleep lasts the wrong time. Prints "CLOCKSWIFT: PASSED/FAILED".
// Build (Mac): swiftc -O -parse-as-library -target arm64-apple-macos14.0 -o t30-clock-swift t30-clock-swift.swift && codesign -s - -f t30-clock-swift
import Darwin

@main
struct ClockSwift {
    static func main() async {
        var tb = mach_timebase_info_data_t()
        mach_timebase_info(&tb)
        func ms(_ ticks: UInt64) -> Double { Double(ticks) * Double(tb.numer) / Double(tb.denom) / 1e6 }
        var bad = 0
        for (label, ask) in [("Task.sleep(nanoseconds: 1 s)", 1000.0), ("Task.sleep(for: .milliseconds(200))", 200.0)] {
            let a = mach_absolute_time()
            if ask == 1000.0 {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
            } else {
                try? await Task.sleep(for: .milliseconds(200))
            }
            let took = ms(mach_absolute_time() - a)
            let ok = took >= ask && took < ask * 1.25 + 20
            if !ok { bad += 1 }
            print("CLOCKTEST| \(ok ? "ok" : "FAIL"): swift \(label) lasts \((took * 1000).rounded() / 1000) ms")
        }
        let clock = ContinuousClock()
        let measured = await clock.measure { try? await Task.sleep(for: .seconds(1)) }
        let s = Double(measured.components.seconds) + Double(measured.components.attoseconds) / 1e18
        let ok = s >= 1.0 && s < 1.25
        if !ok { bad += 1 }
        print("CLOCKTEST| \(ok ? "ok" : "FAIL"): swift ContinuousClock measures Task.sleep(for: .seconds(1)) as \(s) s")
        print("CLOCKSWIFT: \(bad == 0 ? "PASSED" : "FAILED") \(bad == 0 ? 3 : bad)/3")
    }
}
