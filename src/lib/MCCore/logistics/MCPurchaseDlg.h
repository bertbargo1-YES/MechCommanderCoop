#pragma once

#include "logistics/MCLogDialogBox.h"

/// <summary>
/// Port fix (co-op, code review): whether the OK of a buy/sell box still stands when it is
/// pressed. The box tests the wallet when it opens and when its arrows are used, never at OK. Nothing can change the
/// wallet while the box is open in single player; in a co-op campaign a guest's repair bill can, and the host's
/// purchase then took the shared wallet below zero. A buy (even <paramref name="purchaseType"/>) the wallet no longer
/// covers is cancelled there; a sale, and every game outside a co-op campaign, stands as before.
/// </summary>
constexpr bool MCPurchaseStillCovered(bool cooperativeCampaign, int32_t purchaseType, int32_t unitCost,
                                      int32_t quantity, int32_t wallet)
{
    return !cooperativeCampaign || purchaseType % 2 != 0 || quantity <= 0 || unitCost * quantity <= wallet;
}

/// <summary>
/// Port fix (co-op, code review): how many of a spare part a sale takes, given the
/// <paramref name="quantity"/> chosen in the box and the <paramref name="count"/> in stock when OK is pressed. The box
/// opens with the count of that moment as its limit; a guest's refit can take the part while the box is open, and the
/// sale then drove the host's count below zero (the guests refused the sale and kept theirs). Never more than is left.
/// </summary>
constexpr int32_t MCSaleQuantityInStock(int32_t quantity, int32_t count)
{
    const int32_t left = count > 0 ? count : 0;
    return quantity < 0 ? 0 : quantity < left ? quantity : left;
}

/// <summary>
/// The buy/sell dialog: shows the unit cost, a quantity spinner and the resource points left, and calls
/// <see cref="PurchaseCallback"/> with the button and the quantity.
/// </summary>
/// <remarks>Original source: <c>logistics\logdlg.cpp</c> (<c>PurchaseDlg</c>).</remarks>
class MCPurchaseDlg : public MCLogDialogBox
{
public:
    /// <summary>The most a spinner goes to (a game rule; also the quantity when none is given).</summary>
    static constexpr int32_t MaxSpinnerQuantity = 199;
    /// <summary>The most a held arrow repeats up to.</summary>
    static constexpr int32_t MaxRepeatQuantity = 200;
    /// <summary>The spinner's repeat timer (its id, and every 200 ms).</summary>
    static constexpr int32_t RepeatTimer = 6;

    ~MCPurchaseDlg() override { MCPurchaseDlg::Destroy(); }

    /// <summary>
    /// Sets up a purchase of <paramref name="purchaseType"/> (0/1 buy/sell mech, 2/3 pilot, 4/5 component, 6/7
    /// vehicle) at <paramref name="unitCost"/> each, at most <paramref name="maxQuantity"/> (negative =
    /// <see cref="MaxSpinnerQuantity"/>; 1 = no spinner), with two text lines and a copy of <paramref name="picture"/>.
    /// </summary>
    void Init(int32_t purchaseType, int32_t unitCost, int32_t maxQuantity, std::string_view title,
              std::string_view subtitle, MCOptionalRef<const MCGuiPort> picture);

    void Destroy() override;

    /// <summary>The buttons, the spinner (with auto-repeat on its timer) and Enter/Escape.</summary>
    void HandleEvent(MCGuiEvent& event) override;

    /// <summary>Port: draws the base box plus the texts, the costs, the quantity and the kind's picture.</summary>
    void Draw() override;

    /// <summary>Grabs the input, draws and shows the box.</summary>
    void Activate();

    /// <summary>Stops the spinner timer, hides the box and calls the callback with the result and the quantity.</summary>
    void Deactivate(int32_t result);

    /// <summary>The callback that also gets the quantity.</summary>
    void SetCallback(std::function<void(int32_t, int32_t)> newCallback) { PurchaseCallback = std::move(newCallback); }

    /// <summary>Whether one more can be bought: under the maximum, and the resource points pay for it.</summary>
    bool CanAddOne() const;

    /// <summary>The spinner's maximum.</summary>
    int32_t MaxQuantity = 0;
    /// <summary>What is bought or sold: 0/1 mech, 2/3 pilot, 4/5 component, 6/7 vehicle (odd = selling).</summary>
    int32_t PurchaseType = 0;
    /// <summary>The quantity chosen (starts at 1).</summary>
    int32_t Quantity = 0;
    /// <summary>The first text line.</summary>
    std::string Title;
    /// <summary>The second text line (red for a pilot sale).</summary>
    std::string Subtitle;
    /// <summary>Called by <see cref="Deactivate"/> with the result and <see cref="Quantity"/>.</summary>
    std::function<void(int32_t, int32_t)> PurchaseCallback;
    /// <summary>The cost of one (resource points).</summary>
    int32_t UnitCost = 0;

private:
    /// <summary>Which way the held spinner arrow counts (up, or down).</summary>
    bool _SpinUp = false;
};
