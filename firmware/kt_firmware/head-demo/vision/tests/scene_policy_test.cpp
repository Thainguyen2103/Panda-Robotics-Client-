#include "scene_policy.h"
#include "face_tracking.h"

#include <cassert>
#include <initializer_list>

using namespace moonVision;

int main()
{
  ScenePolicy policy;
  for (uint32_t t : {100u, 600u, 1100u})
    policy.observe({t, 1, 3, Emotion::Neutral, 98, true});
  assert(policy.pending(1100) == Prompt::None);

  policy.observe({1700, 1, 3, Emotion::Happy, 60, true});
  policy.observe({2300, 1, 3, Emotion::Happy, 97, true});
  policy.observe({2700, 1, 3, Emotion::Happy, 97, false});
  policy.observe({2900, 1, 3, Emotion::Happy, 90, true});
  assert(policy.pending(2900) == Prompt::None);
  policy.observe({3500, 1, 3, Emotion::Happy, 89, true});
  assert(policy.pending(3500) == Prompt::Happy && policy.faces() == 3);
  assert(policy.pending(5100) == Prompt::None);
  policy.spoken(Prompt::Happy, 3500);

  for (uint32_t t = 4100; t <= 24500; t += 600)
    policy.observe({t, 1, 2, Emotion::Happy, 90, true});
  assert(policy.pending(24500) == Prompt::None);

  policy.observe({25100, 2, 2, Emotion::Unknown, 0, false});
  policy.observe({25700, 2, 2, Emotion::Surprised, 88, true});
  policy.observe({26300, 2, 2, Emotion::Surprised, 90, true});
  assert(policy.pending(26300) == Prompt::None);
  policy.observe({26900, 2, 2, Emotion::Surprised, 93, true});
  assert(policy.pending(26900) == Prompt::Surprised);
  policy.spoken(Prompt::Surprised, 26900);
  // Cached samples and a brief camera interruption cannot repeat a spoken episode.
  policy.restartObservation();
  for (uint32_t t : {47400u, 48000u, 48600u})
    policy.observe({t, 2, 2, Emotion::Surprised, 98, true});
  assert(policy.pending(48600) == Prompt::None);
  for (uint32_t t : {49200u, 49800u, 50400u})
    policy.observe({t, 2, 2, Emotion::Disgusted, 98, true});
  assert(policy.pending(50400) == Prompt::None);
  for (uint32_t t : {51000u, 51600u, 52200u})
    policy.observe({t, 2, 2, Emotion::Surprised, 98, true});
  assert(policy.pending(52200) == Prompt::Surprised);
  policy.spoken(Prompt::Surprised, 52200);
  for (uint32_t t : {52800u, 53400u, 54000u})
    policy.observe({t, 2, 2, Emotion::Fearful, 95, true});
  assert(policy.pending(54000) == Prompt::None);

  ScenePolicy greeting;
  greeting.observePresence(1, 100);
  greeting.observePresence(3, 1200);
  assert(greeting.pending(1500) == Prompt::None);
  assert(greeting.pending(2600) == Prompt::Greeting && greeting.visibleFaces() == 3);
  greeting.spoken(Prompt::Greeting, 2600);
  for (uint32_t t : {3000u, 3600u, 4200u})
    greeting.observe({t, 1, 3, Emotion::Happy, 97, true});
  assert(greeting.pending(4200) == Prompt::None);
  greeting.observe({7800, 1, 3, Emotion::Happy, 97, true});
  assert(greeting.pending(7800) == Prompt::Happy);
  greeting.spoken(Prompt::Happy, 7800);
  greeting.observePresence(0, 10000);
  greeting.observePresence(1, 10300);
  assert(greeting.pending(25000) == Prompt::None);
  greeting.observePresence(0, 26000);
  greeting.observePresence(0, 32000);
  greeting.observePresence(1, 32200);
  assert(greeting.pending(33600) == Prompt::Greeting);

  const Box group[] = {{5, 50, 60, 125}, {89, 110, 145, 183}, {176, 150, 238, 236}};
  assert(closestFace(group, 3, 240, 320) == 1);
  assert(closestFace(group, 0, 240, 320) == -1);
  const auto left = gazeFor(group[0], 240, 320);
  const auto right = gazeFor(group[2], 240, 320);
  assert(left.tracked && left.x < 0 && left.y < 0);
  assert(right.tracked && right.x > 0 && right.y > 0);
  const auto held = readGaze(packGaze(left), GazeHoldMs);
  assert(held.tracked && held.x == left.x && held.y == left.y);
  assert(!readGaze(packGaze(left), GazeHoldMs + 1).tracked);
  assert(overlapsFace(group[1], {100, 124, 156, 197}));
  assert(!overlapsFace(group[0], group[2]));
  const Box crossing[] = {{30, 110, 112, 183}, {110, 115, 168, 184}};
  assert(matchingFace(group[1], crossing, 2) == 1);
  const Box moved[] = {{93, 112, 150, 184}, {151, 120, 220, 191}};
  assert(matchingFace(group[2], moved, 2) == 1 && closestFace(moved, 2, 240, 320) == 0);
}
