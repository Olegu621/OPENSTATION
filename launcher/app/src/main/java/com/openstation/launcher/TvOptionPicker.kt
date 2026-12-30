package com.openstation.launcher

import android.app.Activity
import android.app.Dialog
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/** The owner tracks this dialog and restores the anchor when it closes. */
internal fun Activity.tvOptionPicker(
    title: CharSequence,
    subtitle: CharSequence,
    labels: List<String>,
    selected: Int,
    onSelect: (Int) -> Unit,
): Dialog {
    require(labels.isNotEmpty())
    fun dp(v: Int): Int = TypedValue.applyDimension(
        TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics
    ).toInt()
    val dlg = Dialog(this, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
    dlg.window?.setBackgroundDrawable(GradientDrawable().apply { setColor(Color.argb(195, 8, 9, 9)) })

    val outer =
        FrameLayout(this).apply {
            setPadding(dp(36), dp(24), dp(36), dp(24))
            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }
    val card =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(18), dp(22), dp(16))
            background =
                GradientDrawable().apply {
                    setColor(WizardColors.panel)
                    setStroke(dp(1), WizardColors.border)
                    cornerRadius = dp(10).toFloat()
                }
            layoutParams =
                FrameLayout.LayoutParams(minOf(dp(520), resources.displayMetrics.widthPixels - dp(72)), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER)
        }

    card.addView(
        TextView(this).apply {
            text = title
            setTextColor(WizardColors.text)
            textSize = 20f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
        },
    )
    card.addView(
        TextView(this).apply {
            text = subtitle
            setTextColor(WizardColors.muted)
            textSize = 12.5f
            setPadding(0, dp(3), 0, dp(12))
        },
    )

    val scroll =
        ScrollView(this).apply {
            isFocusable = false
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_NEVER
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
    val listBox =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(0, dp(2), dp(9), dp(4))
        }

    var initialFocus: View? = null
    labels.forEachIndexed { index, label ->
        val chosen = index == selected
        val rowBtn =
            TextView(this).apply {
                text = if (chosen) "✓  $label" else label
                isSelected = chosen
                setTextColor(if (chosen) WizardColors.accent else WizardColors.text)
                textSize = 13.5f
                typeface = if (chosen) Typeface.DEFAULT_BOLD else Typeface.create("sans-serif-medium", Typeface.NORMAL)
                gravity = Gravity.CENTER_VERTICAL or Gravity.START
                setPadding(dp(16), dp(10), dp(16), dp(10))
                setBackgroundResource(R.drawable.bg_choice_tv)
                isFocusable = true
                isFocusableInTouchMode = true
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        bottomMargin = dp(7)
                    }
                setOnClickListener {
                    dlg.dismiss()
                    onSelect(index)
                }
            }
        if (chosen) initialFocus = rowBtn
        listBox.addView(rowBtn)
    }
    scroll.addView(listBox)
    card.addView(scroll)

    val closeBtn =
        TextView(this).apply {
            text = "Закрыть"
            setTextColor(WizardColors.text)
            textSize = 13f
            typeface = Typeface.DEFAULT_BOLD
            isFocusable = true
            gravity = Gravity.CENTER
            setPadding(dp(18), dp(9), dp(18), dp(9))
            setBackgroundResource(R.drawable.bg_choice_tv)
            setOnClickListener { dlg.dismiss() }
            layoutParams =
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    topMargin = dp(10)
                    gravity = Gravity.END
                }
        }
    card.addView(closeBtn)
    outer.addView(card)
    dlg.setContentView(outer)
    val target = initialFocus ?: listBox.getChildAt(0)
    dlg.setOnShowListener {
        TvStage.enterPanel(card, dp(12))
        target.requestFocus()
        target.post {
            if (dlg.isShowing && !outer.hasFocus()) target.requestFocus()
            if (dlg.isShowing && target.isFocused) {
                target.requestRectangleOnScreen(android.graphics.Rect(0, 0, target.width, target.height), true)
            }
        }
    }
    return dlg
}
