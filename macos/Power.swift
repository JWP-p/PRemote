import IOKit.ps
import IOKit.pwr_mgt

@MainActor
final class Power {
    private var assertion: IOPMAssertionID = 0
    private var displayActivity: IOPMAssertionID = 0

    func wakeDisplay() -> Bool {
        IOPMAssertionDeclareUserActivity("PRemote authenticated connection" as CFString,
                                        kIOPMUserActiveRemote, &displayActivity) == kIOReturnSuccess
    }

    func update(connected: Bool) {
        let source = IOPSCopyPowerSourcesInfo()?.takeRetainedValue()
        let onAC = source.flatMap { IOPSGetProvidingPowerSourceType($0)?.takeUnretainedValue() as String? } == kIOPSACPowerValue
        if connected && onAC && assertion == 0 {
            var value: IOPMAssertionID = 0
            if IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep as CFString,
                IOPMAssertionLevel(kIOPMAssertionLevelOn), "PRemote host online" as CFString, &value) == kIOReturnSuccess {
                assertion = value
            }
        } else if (!connected || !onAC) && assertion != 0 {
            IOPMAssertionRelease(assertion)
            assertion = 0
        }
    }
}
