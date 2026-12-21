//
//  ScreenController.swift
//  Vion
//
//  Created by Jarrod Norwell on 19/12/2026.
//

import MetalKit
import UIKit

typealias AspectRatio = (top: (portrait: CGFloat, landscape: CGFloat), bottom: (portrait: CGFloat, landscape: CGFloat))
struct AspectRatioManager {
    static let ratio: AspectRatio = ((544.0 / 960.0, 960.0 / 544.0), (544.0 / 960.0, 960.0 / 544.0))
}

class ScreenController : UIViewController {
    var constraints: (duo: (portrait: [NSLayoutConstraint], landscape: [NSLayoutConstraint]),
                      pad: (portrait: [NSLayoutConstraint], landscape: [NSLayoutConstraint]),
                      phone: (portrait: [NSLayoutConstraint], landscape: [NSLayoutConstraint])) = (([], []), ([], []), ([], []))
    var commonConstraints: [NSLayoutConstraint] = []
    
    var primaryRenderingView: MTKView? = nil
    
    var settingsButton: UIButton? = nil,
        selectButton: UIButton? = nil,
        startButton: UIButton? = nil
    
    var leftThumbstickView: ThumbstickView? = nil,
        rightThumbstickView: ThumbstickView? = nil
    
    var stackView: UIStackView? = nil
    
    var upButton: UIButton? = nil,
        downButton: UIButton? = nil,
        leftButton: UIButton? = nil,
        rightButton: UIButton? = nil
    
    var southButton: UIButton? = nil,
        eastButton: UIButton? = nil,
        northButton: UIButton? = nil,
        westButton: UIButton? = nil
    
    var l1Button: UIButton? = nil,
        r1Button: UIButton? = nil,
        l2Button: UIButton? = nil,
        r2Button: UIButton? = nil
    
    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        
        primaryRenderingView = MTKView(frame: .zero, device: MTLCreateSystemDefaultDevice())
        guard let primaryRenderingView else {
            return
        }
        primaryRenderingView.translatesAutoresizingMaskIntoConstraints = false
        primaryRenderingView.backgroundColor = .black
        primaryRenderingView.contentScaleFactor = 1
        primaryRenderingView.framebufferOnly = true
        primaryRenderingView.preferredFramesPerSecond = 30
        if #available(iOS 26.0, *) {
            primaryRenderingView.clipsToBounds = true
            primaryRenderingView.cornerConfiguration = .corners(radius: .fixed(32.0))
        } else {
            primaryRenderingView.clipsToBounds = true
            primaryRenderingView.layer.cornerCurve = .continuous
            primaryRenderingView.layer.cornerRadius = 32.0
        }
        view.addSubview(primaryRenderingView)
    }
    
    func calculateAspectRatio(isPortrait: Bool, secondary: Bool = false) -> CGFloat {
        let aspectRatio: (top: (portrait: CGFloat, landscape: CGFloat), bottom: (portrait: CGFloat, landscape: CGFloat)) = AspectRatioManager.ratio
        let topOrBottom: (portrait: CGFloat, landscape: CGFloat) = secondary ? aspectRatio.bottom : aspectRatio.top
        return isPortrait ? topOrBottom.portrait : topOrBottom.landscape
    }
    
    func configureConstraintsForScreen() {
        guard let primaryRenderingView else {
            return
        }

        func prioritized(_ constraint: NSLayoutConstraint, _ priority: UILayoutPriority) -> NSLayoutConstraint {
            constraint.priority = priority
            return constraint
        }

        // Aspect-fit: the screen grows as large as it can (the high-priority fill constraint)
        // but is never allowed past the safe area minus `margin` on any side (required).
        // Whichever edge runs out first wins, so it can't go off screen whatever the shape
        // of the display: folded, unfolded, portrait or landscape.
        func aspectFitScreenConstraints(portrait: Bool, margin: CGFloat) -> [NSLayoutConstraint] {
            var result: [NSLayoutConstraint] = [
                // Placement: pinned to the top, centred horizontally (same as before).
                primaryRenderingView.top.constraint(equalTo: view.salg.top, constant: margin),
                primaryRenderingView.centerX.constraint(equalTo: view.salg.centerX),

                // Hard limits: never past any edge of the safe area.
                primaryRenderingView.left.constraint(greaterThanOrEqualTo: view.salg.left, constant: margin),
                primaryRenderingView.right.constraint(lessThanOrEqualTo: view.salg.right, constant: -margin),
                primaryRenderingView.bottom.constraint(lessThanOrEqualTo: view.salg.bottom, constant: -margin)
            ]

            if portrait {
                result += [
                    primaryRenderingView.height.constraint(equalTo: primaryRenderingView.salg.width,
                                                           multiplier: calculateAspectRatio(isPortrait: true)),
                    // Prefer filling the width (old behaviour), unless that would overflow the height.
                    prioritized(primaryRenderingView.width.constraint(equalTo: view.salg.width, constant: -2.0 * margin),
                                .defaultHigh)
                ]
            } else {
                result += [
                    primaryRenderingView.width.constraint(equalTo: primaryRenderingView.salg.height,
                                                          multiplier: calculateAspectRatio(isPortrait: false)),
                    // Prefer filling the height (old behaviour), unless that would overflow the width,
                    // which is what happened on the near-square unfolded Duo in landscape.
                    prioritized(primaryRenderingView.height.constraint(equalTo: view.salg.height, constant: -2.0 * margin),
                                .defaultHigh)
                ]
            }

            return result
        }

        if traitCollection.userInterfaceIdiom == .pad {
            constraints.pad.portrait.append(contentsOf: aspectFitScreenConstraints(portrait: true, margin: 46.0))
            constraints.pad.landscape.append(contentsOf: aspectFitScreenConstraints(portrait: false, margin: 26.0))
            return
        }

        // Unfolded iPhone Duo: iPad-style margins, matching the duo button layout.
        constraints.duo.portrait.append(contentsOf: aspectFitScreenConstraints(portrait: true, margin: 46.0))
        constraints.duo.landscape.append(contentsOf: aspectFitScreenConstraints(portrait: false, margin: 26.0))

        // iPhone, and the folded iPhone Duo.
        constraints.phone.portrait.append(contentsOf: aspectFitScreenConstraints(portrait: true, margin: 26.0))
        constraints.phone.landscape.append(contentsOf: aspectFitScreenConstraints(portrait: false, margin: 26.0))
    }
    
    // MARK: - Constraint storage
    //
    // Add a `duo` set alongside `pad` and `phone`. If your existing type differs,
    // the only requirement is a third portrait/landscape pair named `duo`.
    //
    // struct ControllerConstraints {
    //     struct Orientation {
    //         var portrait: [NSLayoutConstraint] = []
    //         var landscape: [NSLayoutConstraint] = []
    //     }
    //     var pad = Orientation()
    //     var phone = Orientation()
    //     var duo = Orientation()   // iPhone Duo, unfolded (inner display)
    // }

    // MARK: - Device / layout detection

    enum ControllerLayout: Equatable {
        case pad, phone, duo
    }

    /// iPhone Duo reports `.phone` as its idiom both folded and unfolded, so the
    /// unfolded inner display is recognised by its shape instead of a model check:
    /// regular iPhones are roughly 2.2 : 1, while the Duo's inner display (like every
    /// iPad) is close to square. Folded, the outer display is a normal phone shape
    /// and gets the regular iPhone layout.
    static func isNearSquare(_ size: CGSize) -> Bool {
        let longSide = max(size.width, size.height)
        let shortSide = min(size.width, size.height)
        guard shortSide > 0 else { return false }
        return longSide / shortSide < 1.6
    }

    func controllerLayout(for size: CGSize) -> ControllerLayout {
        if traitCollection.userInterfaceIdiom == .pad { return .pad }
        return Self.isNearSquare(size) ? .duo : .phone
    }

    // MARK: - Building constraints

    func configureConstraintsForButtons() {
        guard let stackView: UIStackView,
              let selectButton: UIButton, let startButton: UIButton,
              let leftThumbstickView: ThumbstickView, let rightThumbstickView: ThumbstickView,
              let upButton: UIButton, let downButton: UIButton, let leftButton: UIButton, let rightButton: UIButton,
              let southButton: UIButton, let eastButton: UIButton, let northButton: UIButton, let westButton: UIButton,
              let l1Button: UIButton, let r1Button: UIButton, let l2Button: UIButton, let r2Button: UIButton else {
            return
        }

        // Large, near-square canvas layout. Used by iPad and by an unfolded iPhone Duo.
        // Returns fresh constraints on each call so each device set owns its own objects.
        func largeCanvasConstraints(portrait: Bool) -> [NSLayoutConstraint] {
            if portrait {
                return [
                    southButton.bottom.constraint(equalTo: startButton.salg.top),
                    southButton.right.constraint(equalTo: eastButton.salg.left),

                    eastButton.bottom.constraint(equalTo: southButton.salg.top),
                    eastButton.right.constraint(equalTo: view.salg.right, constant: -20.0),

                    northButton.bottom.constraint(equalTo: eastButton.salg.top),
                    northButton.right.constraint(equalTo: eastButton.salg.left),

                    westButton.bottom.constraint(equalTo: southButton.salg.top),
                    westButton.right.constraint(equalTo: southButton.salg.left),

                    rightThumbstickView.top.constraint(equalTo: northButton.salg.top),
                    rightThumbstickView.left.constraint(equalTo: westButton.salg.left),
                    rightThumbstickView.bottom.constraint(equalTo: southButton.salg.bottom),
                    rightThumbstickView.right.constraint(equalTo: eastButton.salg.right),

                    upButton.left.constraint(equalTo: leftButton.salg.right),
                    upButton.bottom.constraint(equalTo: leftButton.salg.top),

                    leftButton.left.constraint(equalTo: view.salg.left, constant: 20.0),
                    leftButton.bottom.constraint(equalTo: downButton.salg.top),

                    downButton.left.constraint(equalTo: leftButton.salg.right),
                    downButton.bottom.constraint(equalTo: selectButton.salg.top),

                    rightButton.left.constraint(equalTo: downButton.salg.right),
                    rightButton.bottom.constraint(equalTo: downButton.salg.top),

                    leftThumbstickView.top.constraint(equalTo: upButton.salg.top),
                    leftThumbstickView.left.constraint(equalTo: leftButton.salg.left),
                    leftThumbstickView.bottom.constraint(equalTo: downButton.salg.bottom),
                    leftThumbstickView.right.constraint(equalTo: rightButton.salg.right),

                    l1Button.left.constraint(equalTo: view.salg.left, constant: 20.0),
                    l1Button.bottom.constraint(equalTo: upButton.salg.top, constant: -20.0),
                    l1Button.width.constraint(equalTo: l1Button.salg.height, multiplier: 3.0 / 2.0),

                    l2Button.left.constraint(equalTo: view.salg.left, constant: 20.0),
                    l2Button.bottom.constraint(equalTo: l1Button.salg.top, constant: -20.0),
                    l2Button.width.constraint(equalTo: l2Button.salg.height, multiplier: 3.0 / 2.0),

                    r1Button.right.constraint(equalTo: view.salg.right, constant: -20.0),
                    r1Button.bottom.constraint(equalTo: upButton.salg.top, constant: -20.0),
                    r1Button.width.constraint(equalTo: r1Button.salg.height, multiplier: 3.0 / 2.0),

                    r2Button.right.constraint(equalTo: view.salg.right, constant: -20.0),
                    // Fixed: was pinned to r2Button's own top (unsatisfiable). Stacks above R1, mirroring L2.
                    r2Button.bottom.constraint(equalTo: r1Button.salg.top, constant: -20.0),
                    r2Button.width.constraint(equalTo: r2Button.salg.height, multiplier: 3.0 / 2.0),

                    stackView.bottom.constraint(equalTo: view.salg.bottom, constant: -20.0),
                    stackView.centerX.constraint(equalTo: view.salg.centerX)
                ]
            } else {
                return [
                    southButton.bottom.constraint(equalTo: stackView.salg.bottom),
                    southButton.right.constraint(equalTo: eastButton.salg.left),

                    eastButton.bottom.constraint(equalTo: southButton.salg.top),
                    eastButton.right.constraint(equalTo: view.salg.right, constant: -20.0),

                    northButton.bottom.constraint(equalTo: eastButton.salg.top),
                    northButton.right.constraint(equalTo: eastButton.salg.left),

                    westButton.bottom.constraint(equalTo: southButton.salg.top),
                    westButton.right.constraint(equalTo: southButton.salg.left),

                    rightThumbstickView.top.constraint(equalTo: northButton.salg.top),
                    rightThumbstickView.left.constraint(equalTo: westButton.salg.left),
                    rightThumbstickView.bottom.constraint(equalTo: southButton.salg.bottom),
                    rightThumbstickView.right.constraint(equalTo: eastButton.salg.right),

                    upButton.left.constraint(equalTo: leftButton.salg.right),
                    upButton.bottom.constraint(equalTo: leftButton.salg.top),

                    leftButton.left.constraint(equalTo: view.salg.left, constant: 20.0),
                    leftButton.bottom.constraint(equalTo: downButton.salg.top),

                    downButton.left.constraint(equalTo: leftButton.salg.right),
                    downButton.bottom.constraint(equalTo: stackView.salg.bottom),

                    rightButton.left.constraint(equalTo: downButton.salg.right),
                    rightButton.bottom.constraint(equalTo: downButton.salg.top),

                    leftThumbstickView.top.constraint(equalTo: upButton.salg.top),
                    leftThumbstickView.left.constraint(equalTo: leftButton.salg.left),
                    leftThumbstickView.bottom.constraint(equalTo: downButton.salg.bottom),
                    leftThumbstickView.right.constraint(equalTo: rightButton.salg.right),

                    l1Button.bottom.constraint(equalTo: upButton.salg.top, constant: -20.0),
                    l1Button.left.constraint(equalTo: view.salg.left, constant: 20.0),
                    l1Button.width.constraint(equalTo: l1Button.salg.height, multiplier: 3.0 / 2.0),

                    l2Button.left.constraint(equalTo: l1Button.salg.right, constant: 20.0),
                    l2Button.centerY.constraint(equalTo: l1Button.salg.centerY),
                    l2Button.width.constraint(equalTo: l2Button.salg.height, multiplier: 3.0 / 2.0),

                    r1Button.bottom.constraint(equalTo: northButton.salg.top, constant: -20.0),
                    r1Button.right.constraint(equalTo: view.salg.right, constant: -20.0),
                    r1Button.width.constraint(equalTo: r1Button.salg.height, multiplier: 3.0 / 2.0),

                    r2Button.right.constraint(equalTo: r1Button.salg.left, constant: -20.0),
                    r2Button.centerY.constraint(equalTo: r1Button.salg.centerY),
                    r2Button.width.constraint(equalTo: r2Button.salg.height, multiplier: 3.0 / 2.0),

                    stackView.bottom.constraint(equalTo: view.salg.bottom, constant: -20.0),
                    stackView.centerX.constraint(equalTo: view.salg.centerX)
                ]
            }
        }

        if traitCollection.userInterfaceIdiom == .pad {
            constraints.pad.portrait.append(contentsOf: largeCanvasConstraints(portrait: true))
            constraints.pad.landscape.append(contentsOf: largeCanvasConstraints(portrait: false))
            return
        }

        // Phone idiom. Every iPhone gets the phone sets; the duo sets are also built so an
        // iPhone Duo can switch to them when unfolded. They are never activated on other
        // iPhones because those screens are never near-square.
        // Built before the primaryRenderingView guard below so they always exist.
        constraints.duo.portrait.append(contentsOf: largeCanvasConstraints(portrait: true))
        constraints.duo.landscape.append(contentsOf: largeCanvasConstraints(portrait: false))

        constraints.phone.portrait.append(contentsOf: [
            southButton.bottom.constraint(equalTo: startButton.salg.top),
            southButton.right.constraint(equalTo: eastButton.salg.left),

            eastButton.bottom.constraint(equalTo: southButton.salg.top),
            eastButton.right.constraint(equalTo: view.salg.right, constant: -20.0),

            northButton.bottom.constraint(equalTo: eastButton.salg.top),
            northButton.right.constraint(equalTo: eastButton.salg.left),

            westButton.bottom.constraint(equalTo: southButton.salg.top),
            westButton.right.constraint(equalTo: southButton.salg.left),

            rightThumbstickView.top.constraint(equalTo: northButton.salg.top),
            rightThumbstickView.left.constraint(equalTo: westButton.salg.left),
            rightThumbstickView.bottom.constraint(equalTo: southButton.salg.bottom),
            rightThumbstickView.right.constraint(equalTo: eastButton.salg.right),

            upButton.left.constraint(equalTo: leftButton.salg.right),
            upButton.bottom.constraint(equalTo: leftButton.salg.top),

            leftButton.left.constraint(equalTo: view.salg.left, constant: 20.0),
            leftButton.bottom.constraint(equalTo: downButton.salg.top),

            downButton.left.constraint(equalTo: leftButton.salg.right),
            downButton.bottom.constraint(equalTo: selectButton.salg.top),

            rightButton.left.constraint(equalTo: downButton.salg.right),
            rightButton.bottom.constraint(equalTo: downButton.salg.top),

            leftThumbstickView.top.constraint(equalTo: upButton.salg.top),
            leftThumbstickView.left.constraint(equalTo: leftButton.salg.left),
            leftThumbstickView.bottom.constraint(equalTo: downButton.salg.bottom),
            leftThumbstickView.right.constraint(equalTo: rightButton.salg.right),

            l1Button.left.constraint(equalTo: view.salg.left, constant: 20.0),
            l1Button.bottom.constraint(equalTo: upButton.salg.top, constant: -20.0),
            l1Button.width.constraint(equalTo: l1Button.salg.height, multiplier: 3.0 / 2.0),

            l2Button.left.constraint(equalTo: view.salg.left, constant: 20.0),
            l2Button.bottom.constraint(equalTo: l1Button.salg.top, constant: -20.0),
            l2Button.width.constraint(equalTo: l2Button.salg.height, multiplier: 3.0 / 2.0),

            r1Button.right.constraint(equalTo: view.salg.right, constant: -20.0),
            r1Button.bottom.constraint(equalTo: upButton.salg.top, constant: -20.0),
            r1Button.width.constraint(equalTo: r1Button.salg.height, multiplier: 3.0 / 2.0),

            r2Button.right.constraint(equalTo: view.salg.right, constant: -20.0),
            // Fixed: was pinned to r2Button's own top (unsatisfiable). Stacks above R1, mirroring L2.
            r2Button.bottom.constraint(equalTo: r1Button.salg.top, constant: -20.0),
            r2Button.width.constraint(equalTo: r2Button.salg.height, multiplier: 3.0 / 2.0),

            stackView.bottom.constraint(equalTo: view.salg.bottom, constant: -20.0),
            stackView.centerX.constraint(equalTo: view.salg.centerX)
        ])

        guard let primaryRenderingView else {
            return
        }

        constraints.phone.landscape.append(contentsOf: [
            southButton.bottom.constraint(equalTo: stackView.salg.bottom),
            southButton.right.constraint(equalTo: eastButton.salg.left),

            eastButton.bottom.constraint(equalTo: southButton.salg.top),
            eastButton.right.constraint(equalTo: view.salg.right, constant: -20.0),

            northButton.bottom.constraint(equalTo: eastButton.salg.top),
            northButton.right.constraint(equalTo: eastButton.salg.left),

            westButton.bottom.constraint(equalTo: southButton.salg.top),
            westButton.right.constraint(equalTo: southButton.salg.left),

            rightThumbstickView.top.constraint(equalTo: northButton.salg.top),
            rightThumbstickView.left.constraint(equalTo: westButton.salg.left),
            rightThumbstickView.bottom.constraint(equalTo: southButton.salg.bottom),
            rightThumbstickView.right.constraint(equalTo: eastButton.salg.right),

            upButton.left.constraint(equalTo: leftButton.salg.right),
            upButton.bottom.constraint(equalTo: leftButton.salg.top),

            leftButton.left.constraint(equalTo: view.salg.left, constant: 20.0),
            leftButton.bottom.constraint(equalTo: downButton.salg.top),

            downButton.left.constraint(equalTo: leftButton.salg.right),
            downButton.bottom.constraint(equalTo: stackView.salg.bottom),

            rightButton.left.constraint(equalTo: downButton.salg.right),
            rightButton.bottom.constraint(equalTo: downButton.salg.top),

            leftThumbstickView.top.constraint(equalTo: upButton.salg.top),
            leftThumbstickView.left.constraint(equalTo: leftButton.salg.left),
            leftThumbstickView.bottom.constraint(equalTo: downButton.salg.bottom),
            leftThumbstickView.right.constraint(equalTo: rightButton.salg.right),

            l1Button.top.constraint(equalTo: view.top, constant: 30.0),
            l1Button.left.constraint(equalTo: view.left, constant: 30.0),
            l1Button.width.constraint(equalTo: l1Button.salg.height, multiplier: 3.0 / 2.0),

            l2Button.left.constraint(equalTo: l1Button.salg.right, constant: 20.0),
            l2Button.centerY.constraint(equalTo: l1Button.salg.centerY),
            l2Button.width.constraint(equalTo: l2Button.salg.height, multiplier: 3.0 / 2.0),

            r1Button.top.constraint(equalTo: view.top, constant: 30.0),
            r1Button.right.constraint(equalTo: view.right, constant: -30.0),
            r1Button.width.constraint(equalTo: r1Button.salg.height, multiplier: 3.0 / 2.0),

            r2Button.right.constraint(equalTo: r1Button.salg.left, constant: -20.0),
            r2Button.centerY.constraint(equalTo: r1Button.salg.centerY),
            r2Button.width.constraint(equalTo: r2Button.salg.height, multiplier: 3.0 / 2.0),

            stackView.centerY.constraint(equalTo: primaryRenderingView.salg.bottom),
            stackView.centerX.constraint(equalTo: view.salg.centerX)
        ])
    }

    // MARK: - Activating the right set
    //
    // Folding or unfolding an iPhone Duo resizes the window without changing the idiom,
    // so the active set has to be chosen from the current size, and re-chosen whenever
    // that size changes. Replace your existing activate/deactivate logic with this.

    private var activeLayoutKey: (layout: ControllerLayout, portrait: Bool)?

    func applyButtonConstraints(for size: CGSize) {
        let layout = controllerLayout(for: size)
        let portrait = size.height >= size.width
        if let key = activeLayoutKey, key.layout == layout, key.portrait == portrait { return }

        NSLayoutConstraint.deactivate(
            constraints.pad.portrait + constraints.pad.landscape +
            constraints.phone.portrait + constraints.phone.landscape +
            constraints.duo.portrait + constraints.duo.landscape
        )

        let set: (portrait: [NSLayoutConstraint], landscape: [NSLayoutConstraint])
        switch layout {
        case .pad:   set = constraints.pad
        case .phone: set = constraints.phone
        case .duo:   set = constraints.duo
        }
        NSLayoutConstraint.activate(portrait ? set.portrait : set.landscape)
        activeLayoutKey = (layout, portrait)
    }
}
