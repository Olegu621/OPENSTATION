package com.openstation.launcher

import android.graphics.Color
import java.util.Locale

object ScreensaverScenes {
    const val PREF_KEY_SCENE = "screensaver_scene"
    const val SCENE_AUTO = "auto"
    const val SCENE_AURORA = "aurora"
    const val SCENE_BIOLUMINESCENT = "bioluminescent"
    const val SCENE_DOLOMITES = "dolomites"
    const val SCENE_MIST_FOREST = "mist_forest"
    const val SCENE_PLANET_EARTH = "earth_orbit"
    const val SCENE_FIREPLACE = "fireplace"
    const val SCENE_CUSTOM = "custom"

    data class SceneSpec(
        val id: String,
        val title: String,
        val subtitle: String,
        val accentHex: String,
        val secondaryHex: String
    )

    val SCENES: List<SceneSpec> = listOf(
        SceneSpec(
            id = SCENE_AURORA,
            title = "Северное сияние",
            subtitle = "Лофотенские фьорды · Полярная ночь",
            accentHex = "#34D399",
            secondaryHex = "#8B5CF6"
        ),
        SceneSpec(
            id = SCENE_BIOLUMINESCENT,
            title = "Биолюминесценция",
            subtitle = "Тихий прибой · Млечный Путь",
            accentHex = "#22D3EE",
            secondaryHex = "#3B82F6"
        ),
        SceneSpec(
            id = SCENE_DOLOMITES,
            title = "Золотые Доломиты",
            subtitle = "Вершины над морем облаков",
            accentHex = "#FBBF24",
            secondaryHex = "#F97316"
        ),
        SceneSpec(
            id = SCENE_MIST_FOREST,
            title = "Тёмный лес",
            subtitle = "Вековые ели · Ночной туман",
            accentHex = "#34D399",
            secondaryHex = "#0EA5E9"
        ),
        SceneSpec(
            id = SCENE_PLANET_EARTH,
            title = "Планета Земля",
            subtitle = "Вид с орбиты · Живое 60fps видео",
            accentHex = "#38BDF8",
            secondaryHex = "#818CF8"
        ),
        SceneSpec(
            id = SCENE_FIREPLACE,
            title = "Камин 4K",
            subtitle = "Живой огонь · 4K 60fps видео",
            accentHex = "#FB923C",
            secondaryHex = "#EF4444"
        ),
        SceneSpec(
            id = SCENE_CUSTOM,
            title = "Своё фото",
            subtitle = "Загруженные обои с веб-панели",
            accentHex = "#38BDF8",
            secondaryHex = "#818CF8"
        )
    )

    fun isValidPreference(id: String?): Boolean {
        if (id == SCENE_AUTO) return true
        return SCENES.any { it.id == id }
    }

    fun normalizePreference(id: String?): String =
        if (isValidPreference(id)) id!! else SCENE_AUTO

    fun findScene(id: String?): SceneSpec =
        SCENES.firstOrNull { it.id == id } ?: SCENES.first()

    fun preferenceLabel(prefId: String?): String {
        val norm = normalizePreference(prefId)
        if (norm == SCENE_AUTO) return "Автосмена миров"
        return findScene(norm).title
    }

    private val order = listOf(SCENE_AUTO) + SCENES.map { it.id }

    private fun nextIndex(index: Int, delta: Int, count: Int): Int {
        if (NativeNavigation.enabled) return NativeNavigation.scene(index, delta, count)
        val offset = (index.toLong() + delta) % count
        return ((offset + count) % count).toInt()
    }

    fun nextPreference(currentPref: String?): String {
        val idx = order.indexOf(normalizePreference(currentPref))
        return order[nextIndex(idx, 1, order.size)]
    }

    fun stepVisualScene(currentSceneId: String?, delta: Int): SceneSpec {
        val idx = SCENES.indexOfFirst { it.id == currentSceneId }.let { if (it < 0) 0 else it }
        return SCENES[nextIndex(idx, delta, SCENES.size)]
    }

    enum class WeatherIconKind { THUNDER, SNOW, RAIN, FOG, PARTLY, CLOUD, NIGHT, SUN }

    fun weatherIconKind(condition: String?): WeatherIconKind {
        val c = condition.orEmpty().lowercase(Locale.ROOT)
        return when {
            c.contains("thunder") || c.contains("storm") || c.contains("гроз") -> WeatherIconKind.THUNDER
            c.contains("snow") || c.contains("blizzard") || c.contains("sleet") || c.contains("снег") -> WeatherIconKind.SNOW
            c.contains("rain") || c.contains("drizzle") || c.contains("shower") || c.contains("дожд") || c.contains("лив") -> WeatherIconKind.RAIN
            c.contains("fog") || c.contains("mist") || c.contains("haze") || c.contains("туман") -> WeatherIconKind.FOG
            c.contains("partly") || c.contains("broken") || c.contains("few") || c.contains("перемен") || c.contains("малообл") -> WeatherIconKind.PARTLY
            c.contains("overcast") || c.contains("cloud") || c.contains("пасмур") || c.contains("облач") -> WeatherIconKind.CLOUD
            c.contains("night") || c.contains("ноч") -> WeatherIconKind.NIGHT
            else -> WeatherIconKind.SUN
        }
    }

    fun formatTemperature(tempC: Int): String = when {
        tempC > 0 -> "+$tempC°"
        else -> "$tempC°"
    }

    fun localizeWeatherRu(condition: String?, conditionText: String?): String {
        val raw = conditionText?.trim().orEmpty()
        if (raw.isNotEmpty() && raw.none { it in 'A'..'Z' || it in 'a'..'z' }) return raw
        val s = raw.lowercase(java.util.Locale.ROOT)
        return when {
            s.contains("thunder") && s.contains("snow") -> "Снег с грозой"
            s.contains("thunder") && s.contains("rain") -> "Дождь с грозой"
            s.contains("thunder") -> "Гроза"
            s.contains("blizzard") -> "Метель"
            s.contains("blowing snow") -> "Позёмка"
            s.contains("heavy snow") -> "Сильный снег"
            s.contains("moderate snow") -> "Умеренный снег"
            s.contains("light snow") || s.contains("patchy snow") -> "Небольшой снег"
            s.contains("snow shower") -> "Снегопад"
            s.contains("sleet") -> "Мокрый снег"
            s.contains("ice pellet") -> "Ледяная крупа"
            s.contains("snow") -> "Снег"
            s.contains("freezing rain") -> "Ледяной дождь"
            s.contains("freezing drizzle") -> "Ледяная морось"
            s.contains("heavy rain") || s.contains("torrential") -> "Сильный дождь"
            s.contains("moderate rain") -> "Умеренный дождь"
            s.contains("patchy rain") || s.contains("light rain") -> "Небольшой дождь"
            s.contains("rain shower") || s.contains("shower") -> "Ливень"
            s.contains("drizzle") -> "Морось"
            s.contains("rain") -> "Дождь"
            s.contains("freezing fog") -> "Ледяной туман"
            s.contains("fog") -> "Туман"
            s.contains("mist") || s.contains("haze") -> "Дымка"
            s.contains("partly cloudy") || s.contains("partly") -> "Переменная облачность"
            s.contains("overcast") -> "Пасмурно"
            s.contains("cloudy") -> "Облачно"
            s.contains("sunny") || s.contains("clear") -> "Ясно"
            s.contains("fair") -> "Малооблачно"
            raw.isNotEmpty() -> when (condition?.lowercase(java.util.Locale.ROOT)) {
                "storm" -> "Гроза"
                "snow" -> "Снег"
                "rain" -> "Дождь"
                "fog" -> "Туман"
                "partly_cloudy" -> "Переменная облачность"
                "cloudy" -> "Облачно"
                "clear" -> "Ясно"
                else -> raw
            }
            else -> ""
        }
    }

    fun formatWeatherPill(
        valid: Boolean,
        tempC: Int,
        condition: String?,
        conditionText: String?,
        city: String?
    ): String? {
        if (!valid) return null
        val temp = formatTemperature(tempC)
        val desc = localizeWeatherRu(condition, conditionText)
        val loc = city?.trim().orEmpty()
        val tail = listOf(desc, loc).filter { it.isNotEmpty() }.joinToString(" · ")
        return if (tail.isNotEmpty()) "$temp  ·  $tail" else temp
    }

    fun boostSaturationForGlow(rgb: Int): Int {
        val hsv = FloatArray(3)
        Color.colorToHSV(rgb, hsv)
        if (hsv[1] < 0.35f) hsv[1] = 0.55f
        if (hsv[2] < 0.55f) hsv[2] = 0.78f
        return Color.HSVToColor(255, hsv)
    }
}
