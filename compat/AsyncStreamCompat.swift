// AsyncStream.makeStream shim for iOS 16.1 (Swift 5.7 runtime).
//
// makeStream(of:bufferingPolicy:) arrived in Swift 5.9 (_Concurrency) and is
// absent from iOS 16.1's libswift_Concurrency, leaving the app's GOT entry
// null (crash in SystemIntegrationPublisher.init). The 5.7 runtime does
// export AsyncStream.init(_:bufferingPolicy:_:) with all three policies, so
// implement makeStream on top of it. @_silgen_name forces the exact 6.2
// symbol the app imports (a foreign-module extension would mangle
// differently). See work/notes/null-witness.md §4.1.
import _Concurrency

extension AsyncStream {
  @_silgen_name("$sScS10makeStream2of15bufferingPolicyScSyxG6stream_ScS12ContinuationVyx_G12continuationtxm_AG09BufferingE0Oyx__GtFZ")
  public static func makeStream(of elementType: Element.Type = Element.self,
      bufferingPolicy limit: Continuation.BufferingPolicy = .unbounded)
      -> (stream: AsyncStream<Element>, continuation: AsyncStream<Element>.Continuation) {
    var c: AsyncStream<Element>.Continuation!
    let s = AsyncStream<Element>(elementType, bufferingPolicy: limit) { c = $0 }
    return (stream: s, continuation: c)
  }
}
