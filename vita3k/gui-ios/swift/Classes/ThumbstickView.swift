//
//  ThumbstickView.swift
//  Vion
//
//  Created by Jarrod Norwell on 7/5/2026.
//

import UIKit

/// Analog stick for Vita3K.
///
/// Output matches `SceCtrlData.lx/ly/rx/ry`:
///   - 0...255 per axis, 128 = centre
///   - X: 0 = full left,  255 = full right
///   - Y: 0 = full up,    255 = full down  (same direction as UIKit, so no inversion)
///
/// The touch offset from the view's centre is measured against half the width
/// (horizontal) and half the height (vertical), so a touch at the left/right edge
/// is full deflection on X and a touch at the top/bottom edge is full deflection on Y.
class ThumbstickView : UIView, UIGestureRecognizerDelegate {
    typealias VitaAxis = UInt8

    static let axisCenter: VitaAxis = 128
    static let axisMin: VitaAxis = 0
    static let axisMax: VitaAxis = 255

    var label: UILabel? = nil

    private let gradientMask: CAGradientLayer = {
        let gradient = CAGradientLayer()
        gradient.type = .radial
        gradient.colors = [
            UIColor.white.cgColor,
            UIColor.white.cgColor,
            UIColor.clear.cgColor
        ]
        gradient.locations = [0.0, 0.33, 1.0]
        gradient.startPoint = CGPoint(x: 0.5, y: 0.5)
        gradient.endPoint = CGPoint(x: 1.0, y: 1.0)
        return gradient
    }()

    /// Radial dead zone as a fraction of full deflection (0...0.99).
    var deadZone: Double = 0.05

    /// Fraction of the view's half-size at which the stick reaches full deflection (0.1...1).
    /// e.g. 0.7 = min/max are hit 70% of the way from the centre to the edge,
    /// so the user never has to drag all the way to the rim. Anything beyond stays at max.
    var activeRadius: Double = 0.5
    private var touchMoved: Bool = false

    var didClick: (() -> Void)? = nil
    var didUnclick: (() -> Void)? = nil

    /// Called with Vita axis bytes (0...255, centre 128) whenever the stick moves.
    var didDrag: (((x: VitaAxis, y: VitaAxis)) -> Void)? = nil
    var didUndrag: (() -> Void)? = nil

    private(set) var axisValue: (x: VitaAxis, y: VitaAxis) = (ThumbstickView.axisCenter, ThumbstickView.axisCenter) {
        didSet {
            guard axisValue != oldValue else { return }
            didDrag?(axisValue)
        }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        layer.mask = gradientMask

        let imageView: UIImageView = UIImageView(image: UIImage(systemName: "app.background.dotted"))
        imageView.translatesAutoresizingMaskIntoConstraints = false
        imageView.tintColor = .secondarySystemBackground
        addSubview(imageView)

        imageView.top.constraint(equalTo: salg.top).isActive = true
        imageView.left.constraint(equalTo: salg.left).isActive = true
        imageView.bottom.constraint(equalTo: salg.bottom).isActive = true
        imageView.right.constraint(equalTo: salg.right).isActive = true

        label = UILabel()
        guard let label else {
            return
        }
        label.translatesAutoresizingMaskIntoConstraints = false
        label.font = .regular(from: .title3)
        label.textColor = .label
        addSubview(label)

        label.centerX.constraint(equalTo: salg.centerX).isActive = true
        label.centerY.constraint(equalTo: salg.centerY).isActive = true

        let gestureRecognizer: UILongPressGestureRecognizer = UILongPressGestureRecognizer(target: self, action: #selector(longPress(_:)))
        gestureRecognizer.delegate = self
        gestureRecognizer.minimumPressDuration = 2 / 3
        addGestureRecognizer(gestureRecognizer)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    @objc func longPress(_ gestureRecognizer: UILongPressGestureRecognizer) {
        switch gestureRecognizer.state {
        case .began:
            if !touchMoved {
                didClick?()
            }
        case .ended, .cancelled, .failed:
            touchMoved = false
            didUnclick?()
        default:
            break // .changed / .possible: don't spam didUnclick while held
        }
    }

    override func layoutSublayers(of layer: CALayer) {
        super.layoutSublayers(of: layer)
        gradientMask.frame = bounds
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesBegan(touches, with: event)
        isExclusiveTouch = true
        touchMoved = true
        update(with: touches)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesMoved(touches, with: event)
        isExclusiveTouch = true
        touchMoved = true
        update(with: touches)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesEnded(touches, with: event)
        reset()
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesCancelled(touches, with: event)
        reset()
    }

    private func reset() {
        isExclusiveTouch = false
        touchMoved = false
        axisValue = (Self.axisCenter, Self.axisCenter)
        didUndrag?()
    }

    private func update(with touches: Set<UITouch>) {
        guard let touch: UITouch = touches.first else {
            return
        }
        axisValue = vitaAxis(for: touch.location(in: self))
    }

    /// Maps a touch location to Vita axis bytes.
    ///
    /// Full deflection is reached at `activeRadius` of the half-size, not at the rim:
    /// offsetX ranges -(w/2 * activeRadius) ... +(w/2 * activeRadius)  ->  -1 ... +1  ->  0 ... 255
    /// offsetY ranges -(h/2 * activeRadius) ... +(h/2 * activeRadius)  ->  -1 ... +1  ->  0 ... 255
    /// Touches outside that inner region (or outside the view) stay pinned at full deflection
    /// in the direction of the touch.
    private func vitaAxis(for location: CGPoint) -> (x: VitaAxis, y: VitaAxis) {
        let halfW = Float(bounds.width) / 2
        let halfH = Float(bounds.height) / 2
        let active = clamp(Float(activeRadius), 0.1, 1)

        let reachX = halfW * active
        let reachY = halfH * active

        guard reachX > 0, reachY > 0 else {
            return (Self.axisCenter, Self.axisCenter)
        }

        // Offset from centre, scaled so the inner region's edge is ±1.
        // Not clamped per-axis: the radial clamp below keeps diagonals circular.
        var x = (Float(location.x) - halfW) / reachX
        var y = (Float(location.y) - halfH) / reachY

        // Radial dead zone, then rescale so movement starts smoothly at its edge.
        let magnitude = sqrt(x * x + y * y)
        let dz = clamp(Float(deadZone), 0, 0.99)

        guard magnitude > dz else {
            return (Self.axisCenter, Self.axisCenter)
        }

        let scaled = (min(magnitude, 1) - dz) / (1 - dz)
        let scale = scaled / magnitude
        x *= scale
        y *= scale

        // Circle -> square: stretch along the touch direction so the circular input
        // fills the square axis range. Cardinals are unchanged; a full diagonal goes
        // from (0.707, 0.707) to (1, 1), which games expect for full-speed diagonals.
        let maxAxis = max(abs(x), abs(y))
        if maxAxis > 0 {
            let length = sqrt(x * x + y * y)
            let stretch = length / maxAxis
            x = clamp(x * stretch, -1, 1)
            y = clamp(y * stretch, -1, 1)
        }

        return (toAxis(x), toAxis(y))
    }

    /// -1 -> 0, 0 -> 128, +1 -> 255
    private func toAxis(_ value: Float) -> VitaAxis {
        let v = clamp(value, -1, 1)
        let mapped = v < 0
            ? Float(Self.axisCenter) + v * Float(Self.axisCenter)                          // 128 ... 0
            : Float(Self.axisCenter) + v * Float(Self.axisMax - Self.axisCenter)           // 128 ... 255
        return VitaAxis(clamp(mapped.rounded(), Float(Self.axisMin), Float(Self.axisMax)))
    }

    private func clamp(_ value: Float, _ lower: Float, _ upper: Float) -> Float {
        min(max(value, lower), upper)
    }
}
