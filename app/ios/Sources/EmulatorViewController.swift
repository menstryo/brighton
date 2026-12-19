import UIKit

/// The whole app: the guest folder in Documents, a start button, the iOS 6 screen and its buttons
final class EmulatorViewController: UIViewController {
    private let screen = UIView()
    private let status = UILabel()
    private let startButton = UIButton(type: .system)
    private let controls = UIStackView()
    private var link: CADisplayLink?
    private var pixels = [UInt8](repeating: 0, count: 4096 * 4096 * 4 / 4)
    private var serial: UInt64 = 0
    private var frameSize = CGSize.zero
    private var lastStatus = Date.distantPast
    private let colorSpace = CGColorSpaceCreateDeviceRGB()

    /// Documents/10B500 when it holds the guest, Documents itself otherwise
    private var guestFolder: URL {
        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        for name in ["10B500", "9B206", "7C145", "guest"] {
            let folder = documents.appendingPathComponent(name)
            if FileManager.default.fileExists(atPath: folder.appendingPathComponent("disk.hfs").path) { return folder }
        }
        return documents
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = UIColor(white: 0.08, alpha: 1)

        screen.backgroundColor = .black
        screen.layer.contentsGravity = .resizeAspect
        screen.layer.magnificationFilter = .linear
        screen.isMultipleTouchEnabled = false
        screen.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(screen)

        status.textColor = UIColor(white: 0.75, alpha: 1)
        status.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        status.numberOfLines = 0
        status.textAlignment = .center
        status.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(status)

        startButton.setTitle("Start iOS", for: .normal)
        startButton.titleLabel?.font = .systemFont(ofSize: 20, weight: .semibold)
        startButton.addTarget(self, action: #selector(start), for: .touchUpInside)
        startButton.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(startButton)

        controls.axis = .horizontal
        controls.distribution = .fillEqually
        controls.spacing = 8
        controls.translatesAutoresizingMaskIntoConstraints = false
        for (title, kind) in [("Home", 3), ("Power", 4), ("Vol −", 6), ("Vol +", 5)] {
            let button = UIButton(type: .system)
            button.setTitle(title, for: .normal)
            button.tag = kind
            button.addTarget(self, action: #selector(pressDown(_:)), for: .touchDown)
            button.addTarget(self, action: #selector(pressUp(_:)), for: [.touchUpInside, .touchUpOutside, .touchCancel])
            controls.addArrangedSubview(button)
        }
        let stop = UIButton(type: .system)
        stop.setTitle("Stop", for: .normal)
        stop.setTitleColor(.systemRed, for: .normal)
        stop.addTarget(self, action: #selector(stopGuest), for: .touchUpInside)
        controls.addArrangedSubview(stop)
        view.addSubview(controls)

        let guide = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            screen.topAnchor.constraint(equalTo: guide.topAnchor, constant: 4),
            screen.leadingAnchor.constraint(equalTo: guide.leadingAnchor),
            screen.trailingAnchor.constraint(equalTo: guide.trailingAnchor),
            screen.bottomAnchor.constraint(equalTo: controls.topAnchor, constant: -6),
            controls.leadingAnchor.constraint(equalTo: guide.leadingAnchor, constant: 8),
            controls.trailingAnchor.constraint(equalTo: guide.trailingAnchor, constant: -8),
            controls.bottomAnchor.constraint(equalTo: status.topAnchor, constant: -4),
            controls.heightAnchor.constraint(equalToConstant: 40),
            status.leadingAnchor.constraint(equalTo: guide.leadingAnchor, constant: 8),
            status.trailingAnchor.constraint(equalTo: guide.trailingAnchor, constant: -8),
            status.bottomAnchor.constraint(equalTo: guide.bottomAnchor, constant: -4),
            startButton.centerXAnchor.constraint(equalTo: screen.centerXAnchor),
            startButton.centerYAnchor.constraint(equalTo: screen.centerYAnchor),
        ])
        showIdle()
        let link = CADisplayLink(target: self, selector: #selector(tick))
        link.preferredFrameRateRange = CAFrameRateRange(minimum: 30, maximum: 60, preferred: 60)
        link.add(to: .main, forMode: .common)
        self.link = link
    }

    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }
    override var supportedInterfaceOrientations: UIInterfaceOrientationMask { .portrait }

    private func showIdle() {
        let folder = guestFolder
        let ready = ["kernel.macho", "tree.bin", "disk.hfs"].allSatisfy {
            FileManager.default.fileExists(atPath: folder.appendingPathComponent($0).path)
        }
        startButton.isHidden = false
        startButton.isEnabled = ready
        status.text = ready
            ? "Guest: \(folder.lastPathComponent == "Documents" ? "Documents" : folder.lastPathComponent)\nJIT needs StikDebug: enable JIT for Brighton, then press Start"
            : "Put the guest folder (kernel.macho, tree.bin, disk.hfs) from the PC's\n%LOCALAPPDATA%\\brighton\\guests\\10B500 into\nFiles › On My iPhone › Brighton › 10B500"
    }

    @objc private func start() {
        var error = [CChar](repeating: 0, count: 512)
        // 512 MiB fits the memory iOS gives an app on 3-4 GB devices next to the JIT and the GL driver
        let result = guestFolder.path.withCString { brighton_host_start($0, 512, &error, error.count) }
        if result != 0 {
            status.text = "Could not start: " + String(cString: error)
            return
        }
        startButton.isHidden = true
        UIApplication.shared.isIdleTimerDisabled = true
    }

    @objc private func stopGuest() { brighton_host_stop() }

    @objc private func pressDown(_ sender: UIButton) { brighton_host_input(Int32(sender.tag), 0, 0, 1) }
    @objc private func pressUp(_ sender: UIButton) { brighton_host_input(Int32(sender.tag), 0, 0, 0) }

    @objc private func tick() {
        var error = [CChar](repeating: 0, count: 512)
        let state = brighton_host_state(&error, error.count)
        if state != Int32(BRIGHTON_HOST_RUNNING) {
            if !startButton.isHidden { return }
            UIApplication.shared.isIdleTimerDisabled = false
            showIdle()
            if state == Int32(BRIGHTON_HOST_FAILED) { status.text = "Stopped: " + String(cString: error) }
            return
        }
        var width: UInt32 = 0, height: UInt32 = 0
        let copied = pixels.withUnsafeMutableBytes { buffer in
            brighton_host_frame(buffer.baseAddress!.assumingMemoryBound(to: UInt8.self), buffer.count, &width, &height, &serial)
        }
        if copied < 0 {
            pixels = [UInt8](repeating: 0, count: Int(width) * Int(height) * 4)
        } else if copied == 1 {
            let length = Int(width) * Int(height) * 4
            let data = Data(pixels[0..<length]) as CFData
            if let provider = CGDataProvider(data: data),
               let image = CGImage(width: Int(width), height: Int(height), bitsPerComponent: 8, bitsPerPixel: 32,
                                   bytesPerRow: Int(width) * 4, space: colorSpace,
                                   bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                                   provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent) {
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                screen.layer.contents = image
                CATransaction.commit()
                frameSize = CGSize(width: Int(width), height: Int(height))
            }
        }
        if Date().timeIntervalSince(lastStatus) >= 1 {
            lastStatus = Date()
            var mips = 0.0
            var jit: Int32 = 0
            brighton_host_speed(&mips, &jit)
            status.text = String(format: "%.0f MIPS · %@", mips, jit != 0 ? "JIT" : "interpreter (no JIT: enable it with StikDebug)")
        }
    }

    // MARK: touches, in the portrait panel's pixels

    private func panelPoint(_ touch: UITouch) -> CGPoint? {
        var panelWidth: UInt32 = 0, panelHeight: UInt32 = 0
        brighton_host_panel(&panelWidth, &panelHeight)
        guard panelWidth > 0, frameSize.width > 0 else { return nil }
        let bounds = screen.bounds
        let scale = min(bounds.width / frameSize.width, bounds.height / frameSize.height)
        let shown = CGSize(width: frameSize.width * scale, height: frameSize.height * scale)
        let origin = CGPoint(x: (bounds.width - shown.width) / 2, y: (bounds.height - shown.height) / 2)
        let point = touch.location(in: screen)
        var x = (point.x - origin.x) / scale, y = (point.y - origin.y) / scale
        x = min(max(x, 0), frameSize.width - 1)
        y = min(max(y, 0), frameSize.height - 1)
        if frameSize.width > frameSize.height {
            // a landscape frame is the portrait panel turned with its top to the left
            (x, y) = (CGFloat(panelWidth) - 1 - y, x)
        }
        return CGPoint(x: x, y: y)
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) { send(touches, kind: 0) }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) { send(touches, kind: 1) }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { send(touches, kind: 2) }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { send(touches, kind: 2) }

    private func send(_ touches: Set<UITouch>, kind: Int32) {
        guard let touch = touches.first, touch.view === screen || screen.bounds.contains(touch.location(in: screen)),
              let point = panelPoint(touch) else { return }
        brighton_host_input(kind, Double(point.x), Double(point.y), kind == 2 ? 0 : 1)
    }
}
