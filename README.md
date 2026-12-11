# Station météo ESP32

## Description

Station météo réalisée avec un ESP32. Elle mesure la température et l’humidité, affiche les plages mesurées avec des LEDs et transmet les données au réseau météo de la classe via MQTT.

## Matériel

- ESP32
- Capteur DHT11
- 6 LEDs : 3 pour la température et 3 pour l’humidité
- 6 résistances adaptées aux LEDs
- Bouton poussoir
- Breadboard et fils de connexion
- Câble USB

## Branchement

- DHT11 : signal sur GPIO 4
- Bouton poussoir : GPIO 27 et GND
- LEDs température : GPIO 16 (bleue), GPIO 17 (verte), GPIO 18 (rouge)
- LEDs humidité : GPIO 19 (bleue), GPIO 21 (verte), GPIO 22 (rouge)
- Chaque LED est reliée avec une résistance.
- Les composants partagent la masse GND de l’ESP32.

## Fonctionnement

- La station mesure la température et l’humidité.
- Une LED indique la plage de température et une autre celle d’humidité.
- Un appui bref sur le bouton déclenche une mesure.
- Un appui maintenu pendant 5 secondes réinitialise la configuration Wi-Fi de la station.
- Lorsque la station est configurée et acceptée par le hub, elle transmet les mesures.

## Seuils des LEDs

### Température

- Bleu : moins de 15 °C
- Vert : de 15 °C à moins de 25 °C
- Rouge : 25 °C et plus

### Humidité

- Bleu : moins de 40 %
- Vert : de 40 % à moins de 60 %
- Rouge : 60 % et plus

## Installation

1. Ouvrir `station_v1_0.ino` dans l’IDE Arduino.
2. Installer les bibliothèques nécessaires : `PubSubClient`, `ArduinoJson` et `DHT sensor library`.
3. Sélectionner la carte ESP32 et le port correspondant.
4. Téléverser le programme.
5. Connecter le téléphone au réseau de configuration de la station et remplir le formulaire.

## Équipe

- Équipe : Nicia
- Membres : Alexia MEA , Bérenice KENNE , Ulrich TAGHO
- Date : 11/12/2026
- schema wokwi : https://wokwi.com/projects/483124110717362177
