1 stub WinBioNotifyPasswordChange
2 stub _BioLogonIdentifiedUser

@ stub WinBioAcquireFocus
@ stub WinBioAsyncEnumBiometricUnits
@ stub WinBioAsyncEnumDatabases
@ stub WinBioAsyncEnumServiceProviders
@ stub WinBioAsyncMonitorFrameworkChanges
@ stub WinBioAsyncOpenFramework
@ stub WinBioAsyncOpenSession
@ stub WinBioCancel
@ stub WinBioCaptureSample
@ stub WinBioCaptureSampleWithCallback
@ stub WinBioCloseFramework
@ stdcall WinBioCloseSession(long)
@ stub WinBioControlUnit
@ stub WinBioControlUnitPrivileged
@ stdcall WinBioDeleteTemplate(long long ptr long)
@ stub WinBioDiscardTicket
@ stub WinBioEnrollAuthorize
@ stub WinBioEnrollBegin
@ stub WinBioEnrollCapture
@ stub WinBioEnrollCaptureWithCallback
@ stub WinBioEnrollCommit
@ stub WinBioEnrollDiscard
@ stub WinBioEnrollRevoke
@ stub WinBioEnrollSelect
@ stdcall WinBioEnumBiometricUnits(long ptr ptr)
@ stub WinBioEnumDatabases
@ stdcall WinBioEnumEnrollments(long long ptr ptr ptr)
@ stdcall WinBioEnumServiceProviders(long ptr ptr)
@ stdcall WinBioFree(ptr)
@ stdcall -arch=win64 WinBioGetCredentialState(ptr long ptr)
@ stub -arch=win32 WinBioGetCredentialState
@ stub WinBioGetCredentialWithTicket
@ stub WinBioGetDomainLogonSetting
@ stub WinBioGetEnabledSetting
@ stub WinBioGetEnrolledFactors
@ stub WinBioGetGestureMetadata
@ stub WinBioGetLastBioUseTime
@ stub WinBioGetLogonSetting
@ stub WinBioGetPolicyProtectionSupport
@ stub WinBioGetProperty
@ stub WinBioGetProtectionPolicy
@ stub WinBioIdentify
@ stub WinBioIdentifyAndReleaseTicket
@ stub WinBioIdentifyWithCallback
@ stub WinBioLocateSensor
@ stub WinBioLocateSensorWithCallback
@ stub WinBioLockUnit
@ stub WinBioLogonIdentifiedUser
@ stub WinBioMonitorPresence
@ stub WinBioNgcAuthorizeEnrollment
@ stub WinBioNgcCloseAuthorizationSession
@ stub WinBioNgcGetAuthorizationWithTicket
@ stub WinBioNgcOpenAuthorizationSession
@ stdcall WinBioOpenSession(long long long ptr long ptr ptr)
@ stub WinBioProtectData
@ stub WinBioProtectDataWithPolicy
@ stub WinBioRegisterEventMonitor
@ stub WinBioRegisterServiceMonitor
@ stub WinBioReleaseFocus
@ stdcall WinBioRemoveAllCredentials()
@ stdcall WinBioRemoveAllDomainCredentials()
@ stdcall -arch=win64 WinBioRemoveCredential(ptr long)
@ stub -arch=win32 WinBioRemoveCredential
@ stub WinBioSetCredential
@ stub WinBioSetMSACredential
@ stub WinBioSetProperty
@ stub WinBioUnlockUnit
@ stub WinBioUnprotectData
@ stub WinBioUnregisterEventMonitor
@ stub WinBioUnregisterServiceMonitor
@ stub WinBioVerify
@ stub WinBioVerifyAndReleaseTicket
@ stub WinBioVerifyWithCallback
@ stub WinBioWait
